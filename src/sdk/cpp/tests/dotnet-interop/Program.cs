using System.Text.Json;
using NodeDeck.Client;
using NodeDeck.Core.Protocol;
using NodeDeck.Gateway;
using NodeDeck.Transport.Tcp;
using System.Net;

if (args.FirstOrDefault() == "--serve")
{
    var descriptor = new ValueDescriptor
    {
        Type = NodeDeck.Core.Protocol.ValueType.Object,
        Properties = new Dictionary<string, ValueDescriptor> { ["message"] = new() { Type = NodeDeck.Core.Protocol.ValueType.String } },
        Required = ["message"], AdditionalProperties = false
    };
    await using var gateway = new GatewayBuilder("dotnet-executor", "Interop executor", "interop-secret")
        .AddCommand(new GatewayCommand("device.echo", "Echo", null, descriptor, descriptor,
            (arguments, _) => ValueTask.FromResult(arguments.Clone())))
        .Build(new TcpJsonServer(IPAddress.Loopback, int.Parse(args[1])));
    gateway.Start();
    Console.WriteLine(".NET interop executor ready");
    await Task.Delay(TimeSpan.FromMinutes(2));
    return;
}

var port = args.Length > 0 ? int.Parse(args[0]) : 5050;
var routed = args.Contains("--node");
using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(30));
await using var client = await NodeDeckClientConnection.ConnectAsync("127.0.0.1", port,
    "interop-secret", "dotnet-interop", cancellationToken: timeout.Token,
    expectedGatewayId: routed ? "cpp-node" : "cpp-executor");
var catalog = await client.GetCapabilitiesAsync(timeout.Token);
if (routed)
{
    var connection = catalog.GetProperty("commands")[0].GetProperty("id").GetString()!;
    var selected = await client.InvokeAsync(connection, new { }, cancellationToken: timeout.Token);
    if (selected.GetProperty("status").GetString() != "completed") throw new Exception(selected.ToString());
    catalog = await client.GetCapabilitiesAsync(timeout.Token);
}
var capabilities = catalog.Deserialize<CapabilitiesDocument>(ProtocolJson.Options)!;
ProtocolValidator.ValidateCapabilities(capabilities);
var ui = (await client.GetUiAsync(timeout.Token)).Deserialize<UiDocument>(ProtocolJson.Options)!;
ProtocolValidator.ValidateUi(ui, capabilities);
if (ui.CapabilitiesRevision != capabilities.Revision) throw new Exception("Catalog/UI revision mismatch");
var invocation = await client.InvokeAsync("device.echo", new { message = "Привет ESP32 😀" }, ui.Revision, timeout.Token);
JsonElement operation = invocation;
if (invocation.GetProperty("status").GetString() == "accepted")
{
    var operationToken = invocation.GetProperty("operationToken").GetString()!;
    do
    {
        await Task.Delay(capabilities.Limits.MinPollIntervalMs, timeout.Token);
        operation = await client.GetOperationAsync(operationToken, timeout.Token);
    } while (operation.GetProperty("status").GetString() is "running" or "queued");
}
if (operation.GetProperty("status").GetString() != "completed" ||
    operation.GetProperty("output").GetProperty("message").GetString() != "Привет ESP32 😀")
    throw new Exception(operation.ToString());
var rejected = await client.InvokeAsync("device.echo", new { message = 42 }, cancellationToken: timeout.Token);
if (rejected.GetProperty("error").GetProperty("code").GetString() != "invalid_arguments")
    throw new Exception("Invalid arguments were accepted");
Console.WriteLine(routed ? $".NET → C++ node → {capabilities.Gateway.Id}: PASS" : ".NET → C++ executor: PASS");
