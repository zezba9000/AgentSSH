using AgentManager;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Net.Http.Json;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;

static void Check(bool ok, string message)
{
    if (!ok) throw new Exception(message);
}

static int FreePort()
{
    using var socket = new TcpListener(IPAddress.Loopback, 0);
    socket.Start();
    return ((IPEndPoint)socket.LocalEndpoint).Port;
}

// Cut the connection after receiving a command, before acknowledging it.
// Inspect the next session directly so even a successful replay fails the test.
static async Task TestReconnect(bool bridge, CancellationToken token)
{
    using var listener = new TcpListener(IPAddress.Loopback, 0);
    listener.Start();
    int port = ((IPEndPoint)listener.LocalEndpoint).Port;
    var settings = new Settings { Http = bridge, HttpStart = FreePort() };
    var device = settings.Merge(new Report("retry", port, "127.0.0.1", "", "", "", "", 0, false, false), false);
    var states = Channel.CreateUnbounded<string>();
    using var web = new HttpClient { BaseAddress = new Uri($"http://127.0.0.1:{device.HttpPort}/") };
    var client = new AsshClient(AsshClient.Locate(), device, settings, "loopback-test",
        _ => { }, state => states.Writer.TryWrite(state));

    async Task<HttpResponseMessage> Post(string command)
    {
        using var body = new StringContent(JsonSerializer.Serialize(new { command }), Encoding.UTF8, "application/json");
        return await web.PostAsync("command", body, token);
    }

    async Task<StreamReader> Login(TcpClient peer, bool initial)
    {
        var stream = peer.GetStream();
        var reader = new StreamReader(stream, leaveOpen: true);
        await stream.WriteAsync("ASSH/1 PASSWORD\n"u8.ToArray(), token);
        Check(await reader.ReadLineAsync(token) == "loopback-test", "Reconnect password");
        await stream.WriteAsync("ASSH/1 READY\n"u8.ToArray(), token);
        if (bridge || initial)
        {
            Check(await reader.ReadLineAsync(token) == (bridge ? "pwd" : "shell"), "Session setup");
            await stream.WriteAsync("OK 1\n/"u8.ToArray(), token);
        }
        Check(await states.Reader.ReadAsync(token) == "Connected", "Reconnect ready");
        return reader;
    }

    try
    {
        using var first = await listener.AcceptTcpClientAsync(token);
        using var before = await Login(first, true);
        Task<HttpResponseMessage>? failed = null;
        if (bridge) failed = Post("echo once");
        else await client.Send("echo once");
        Check(await before.ReadLineAsync(token) == "echo once", "Initial command");
        var elapsed = Stopwatch.StartNew();
        first.Close();
        Check(await states.Reader.ReadAsync(token) == "Reconnecting", "Lost session");
        if (failed != null)
        {
            using var result = await failed;
            Check(result.StatusCode == HttpStatusCode.BadGateway, "Interrupted command fails once");
            using var offline = await Post("echo offline");
            Check(offline.StatusCode == HttpStatusCode.ServiceUnavailable, "Do not queue while offline");
        }
        else await client.Send("echo offline");

        using var interrupted = await listener.AcceptTcpClientAsync(token);
        Check(elapsed.ElapsedMilliseconds >= 4800, "Retry was too early");
        elapsed.Restart();
        interrupted.Close(); // Transport dropped during the first reconnect.
        using var retry = await listener.AcceptTcpClientAsync(token);
        Check(elapsed.ElapsedMilliseconds >= 4800, "Failed retry must wait another five seconds");
        using var after = await Login(retry, false);
        Task<HttpResponseMessage>? next = null;
        if (bridge) next = Post("echo next");
        else await client.Send("echo next");
        Check(await after.ReadLineAsync(token) == "echo next", "Do not replay interrupted or offline commands");
        await retry.GetStream().WriteAsync("OK 4\nnext"u8.ToArray(), token);
        if (next != null)
        {
            using var result = await next;
            Check(result.IsSuccessStatusCode, "Reconnected HTTP bridge");
        }
        retry.Close();
        Check(await states.Reader.ReadAsync(token) == "Reconnecting", "Idle socket loss");
    }
    finally { client.Stop(); await client.Completion.WaitAsync(TimeSpan.FromSeconds(5)); }
}

static Process Server(int port, string options)
{
    var executable = Path.Combine(Path.GetDirectoryName(AsshClient.Locate())!,
        OperatingSystem.IsWindows() ? "asshd.exe" : "asshd");
    var start = new ProcessStartInfo(executable, $"--bind 127.0.0.1 --no-exec -p {port} {options}")
    {
        CreateNoWindow = true, RedirectStandardError = true, RedirectStandardOutput = true, UseShellExecute = false
    };
    start.Environment["ASSH_PASSWORD"] = "loopback-test";
    return Process.Start(start)!;
}

static async Task<Report?> Discover()
{
    using var socket = new UdpClient(new IPEndPoint(IPAddress.Loopback, 0));
    const string nonce = "00112233445566778899AABBCCDDEEFF";
    await socket.SendAsync(Encoding.ASCII.GetBytes("ASSH-DISCOVER/1 " + nonce), new IPEndPoint(IPAddress.Loopback, 2222));
    using var timeout = new CancellationTokenSource(1500);
    try
    {
        var packet = await socket.ReceiveAsync(timeout.Token);
        Check(Discovery.Parse(packet, "other") == null, "Wrong challenge accepted.");
        return Discovery.Parse(packet, nonce);
    }
    catch (OperationCanceledException) { return null; }
    catch (SocketException e) when (e.SocketErrorCode is SocketError.ConnectionReset or SocketError.ConnectionRefused)
    { return null; }
}

using var deadline = new CancellationTokenSource(60000);
var token = deadline.Token;
using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(5) };
await Task.WhenAll(TestReconnect(false, token), TestReconnect(true, token));
foreach (bool encrypt in new[] { false, true })
{
    int port = FreePort();
    using var server = Server(port, encrypt ? "--encrypt" : "");
    try
    {
        Check((await server.StandardOutput.ReadLineAsync(token))?.Contains("listening") == true, "Listener startup");
        var info = await Discover() ?? throw new Exception("No valid discovery reply.");
        Check(info.Port == port && info.Encrypted == encrypt && !info.NatOpen && info.Name != "", "Discovery fields");
        var settings = new Settings { Encrypt = encrypt, HttpStart = FreePort() };
        foreach (bool bridge in new[] { false, true })
        {
            settings.Http = bridge;
            // Only the chosen address reaches the listener. Exercise both defaults.
            var device = bridge
                ? settings.Merge(info with { LocalIp = "127.0.0.2", RemoteIp = info.LocalIp }, true)
                : settings.Merge(info with { RemoteIp = "127.0.0.2" }, false);
            device.HttpPort = FreePort();
            var ready = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            var done = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            StringBuilder output = new();
            var client = new AsshClient(AsshClient.Locate(), device, settings, "loopback-test",
                chunk =>
                {
                    lock (output)
                    {
                        output.Append(chunk);
                        if (output.ToString().Contains("test-output" + Environment.NewLine) &&
                            output.ToString().Split("test-output").Length >= 3) done.TrySetResult();
                    }
                },
                state =>
                {
                    device.State = state;
                    if (state == "Connected") ready.TrySetResult();
                    else ready.TrySetException(new Exception(output.ToString()));
                });
            try
            {
                await ready.Task.WaitAsync(TimeSpan.FromSeconds(8));
                if (bridge)
                {
                    await client.Send("echo ignored");
                    var url = $"http://127.0.0.1:{device.HttpPort}";
                    using var body = new StringContent("{\"command\":\"echo test-output\"}", Encoding.UTF8, "application/json");
                    var response = await http.PostAsync(url + "/command", body, token);
                    Check((await response.Content.ReadAsStringAsync(token)).Contains("test-output"), "HTTP reply");
                    Check(!output.ToString().Contains("ignored"), "HTTP tab must be read only");
                }
                else await client.Send("echo test-output");
                await done.Task.WaitAsync(TimeSpan.FromSeconds(5));
                Check(!output.ToString().Contains("loopback-test"), "Password leaked.");
            }
            finally { client.Stop(); await client.Completion.WaitAsync(token); }
        }
    }
    finally { if (!server.HasExited) server.Kill(); await server.WaitForExitAsync(token); }
}

using (var disabled = Server(FreePort(), "--no-discovery"))
{
    try
    {
        Check((await disabled.StandardOutput.ReadLineAsync(token))?.Contains("listening") == true, "Disabled server startup");
        Check(await Discover() == null, "Discovery disabled");
    }
    finally { if (!disabled.HasExited) disabled.Kill(); await disabled.WaitForExitAsync(token); }
}
using (var invalid = Server(FreePort(), "--nat"))
{
    await invalid.WaitForExitAsync(token);
    Check(invalid.ExitCode != 0 && (await invalid.StandardError.ReadToEndAsync(token)).Contains("Cannot map"), "Loopback NAT");
}

var config = new Settings();
var report = new Report("Desktop", 2222, "192.168.1.2", "203.0.113.2", "Linux", "ARM", "GPU", 1234, true, true);
var first = config.Merge(report, false);
Check(first.Enabled, "New devices default to enabled");
Check(first.TabTitle == "Deskto...", "Long device tab title");
Check(new Device { Info = report with { Name = "fedora" } }.TabTitle == "fedora", "Six-character tab title");
Check(new Device { Info = report with { Name = "mini" } }.TabTitle == "mini", "Short tab title");
Check(first.HttpPort == 8082, "HTTP range");
first.HttpPort = 8099;
config.Merge(report with { LocalIp = "192.168.1.3" }, false);
var imported = config.Merge(report, true);
Check(config.Devices.Count == 2 && first.HttpPort == 8099 && first.Info.LocalIp.EndsWith(".3"), "Rediscovery");
Check(!first.UseRemote && first.TargetIp == first.Info.LocalIp, "LAN devices default to local IP");
Check(imported.UseRemote && imported.TargetIp == report.RemoteIp, "Imports default to remote IP");
first.UseRemote = true;
imported.UseRemote = false;
imported.Enabled = false;
config.Merge(first.Info, false);
config.Merge(report, true);
Check(first.UseRemote && !imported.UseRemote, "Refresh preserves individual address choices");
Check(config.EnabledDevices.Single() == first && imported.State == "Disabled", "Keep disabled devices out of Start");
imported.HttpPort = 8099;
try { config.ValidatePorts(); throw new Exception("Port collision"); } catch (InvalidOperationException) { }
imported.HttpPort = 8100;
var file = Path.GetTempFileName();
try
{
    // Before per-device selection, only the settings root had a useRemote field.
    File.WriteAllText(file, JsonSerializer.Serialize(new { useRemote = false,
        devices = new[] { new { info = report, imported = true, httpPort = 8099 } } }));
    Check(Settings.Load(file).Devices.Single() is { UseRemote: true, Enabled: true }, "Legacy import defaults");
    config.Save(file);
    config = Settings.Load(file);
    Check(config.Devices.Count == 2 && config.Devices[0].HttpPort == 8099, "Settings round trip");
    Check(config.Devices[0].UseRemote && !config.Devices[1].UseRemote, "Saved address overrides");
    Check(!config.Devices[1].Enabled, "Saved enable setting");
}
finally { File.Delete(file); }

config.HttpStart = 8990;
var exported = config.ExportDevices();
var savedText = Encoding.UTF8.GetString(exported);
Check(!savedText.Contains("\"state\"") && !savedText.Contains("\"apiPort\"") &&
    !savedText.Contains("\"password\""), "Device lists exclude live state, manager settings and credentials");
var restored = new Settings { ApiPort = 7000 };
var other = restored.Merge(report with { Name = "Unrelated" }, false);
restored.Merge(report, false);
Check(await restored.LoadDevices(new MemoryStream(exported), token) == 2, "Load device count");
Check(restored.Devices.Count == 3 && restored.Devices[0] == other && restored.ApiPort == 7000 &&
    restored.HttpStart == 8990 && restored.Devices[1].Info == first.Info && restored.Devices[1].HttpPort == 8099 &&
    restored.Devices[1].UseRemote && !restored.Devices[2].UseRemote && !restored.Devices[2].Enabled,
    "Merge portable list, preserving unrelated devices and addressing choices");
var snapshot = restored.ExportDevices();
foreach (var invalid in new[] { "{", "{}", savedText.Replace("8099", "8100"), savedText.Replace("8099", "7000") })
{
    try
    {
        await restored.LoadDevices(new MemoryStream(Encoding.UTF8.GetBytes(invalid)), token);
        throw new Exception("Accepted invalid device list");
    }
    catch (Exception e) when (e is JsonException or InvalidDataException or InvalidOperationException) { }
    Check(restored.ExportDevices().SequenceEqual(snapshot), "Invalid load must leave the previous list intact");
}

int apiPort = FreePort();
var api = new DirectoryApi(apiPort);
config.Http = true;
config.Devices[0].State = "Connected";
api.Update(config);
await using (var listener = new DirectoryServer(IPAddress.Loopback, apiPort, api.Handle, Console.WriteLine))
{
    var url = $"http://127.0.0.1:{apiPort}";
    var json = await http.GetFromJsonAsync<JsonElement>(url + "/devices", token);
    Check(json.GetProperty("devices")[0].GetProperty("httpUrl").GetString() == "http://127.0.0.1:8099", "Device URL");
    var rows = json.GetProperty("devices");
    Check(rows[0].GetProperty("enabled").GetBoolean() && !rows[1].GetProperty("enabled").GetBoolean()
        && rows[1].GetProperty("state").GetString() == "Disabled" &&
        rows[1].GetProperty("httpUrl").ValueKind == JsonValueKind.Null, "Disabled API device");
    Check(!json.TryGetProperty("useRemote", out _) && rows[0].GetProperty("useRemote").GetBoolean()
        && !rows[1].GetProperty("useRemote").GetBoolean(), "Per-device IP flags");
    Check(rows[0].GetProperty("targetIp").GetString() == first.Info.RemoteIp &&
        rows[1].GetProperty("targetIp").GetString() == imported.Info.LocalIp, "Mixed API destinations");
    json = await http.GetFromJsonAsync<JsonElement>(url + "/status", token);
    Check(json.GetProperty("connectedCount").GetInt32() == 1, "Connected count");
    using var foreign = new HttpRequestMessage(HttpMethod.Get, url + "/status");
    foreign.Headers.Host = "other.example";
    Check(!(await http.SendAsync(foreign, token)).IsSuccessStatusCode, "Unexpected host");
}

int sharePort = FreePort();
Check(Dialogs.TryParseAddress("  tcp://example.org:9400/  ", 8081, out var dns, out var customPort)
    && dns == "example.org" && customPort == 9400, "Share URL with custom port");
Check(Dialogs.TryParseAddress("example.org", 9021, out _, out var fallback) && fallback == 9021,
    "Host without port uses configured share port");
foreach (string invalid in new[] { "", ":8081", "host:", "host:0", "host:65536", "host:abc",
    "user@host:8081", "host:8081/path", "host:8081?test", "203.0.113.10:82:83" })
    Check(!Dialogs.TryParseAddress(invalid, 8081, out _, out _), $"Invalid share address accepted: {invalid}");
using var directory = new RemoteDirectory("directory-only");
directory.Update(config);
await using (var share = new DirectoryServer(IPAddress.Loopback, sharePort, directory.Handle, Console.WriteLine))
{
    Check(Dialogs.TryParseAddress($"127.0.0.1:{sharePort}", 8081, out var host, out var port), "Share address");
    var list = await RemoteDirectory.Fetch(host, port, "directory-only", token);
    Check(list.Length == 1 && list[0] == first.Info, "Share only local reports");
    try
    {
        await RemoteDirectory.Fetch("127.0.0.1", sharePort, "wrong", token);
        throw new Exception("Wrong sharing password accepted");
    }
    catch (InvalidDataException) { }
}
Console.WriteLine("AgentManager loopback tests passed.");
