using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace AgentHost;

// Both listeners use immutable snapshots. Network tasks never touch UI collections.
internal sealed class DirectoryServer : IAsyncDisposable
{
    private readonly TcpListener listener;
    private readonly CancellationTokenSource stopping = new();
    private readonly Task loop;
    private readonly Func<NetworkStream, CancellationToken, Task> handle;
    private readonly Action<string> log;

    public DirectoryServer(IPAddress ip, int port, Func<NetworkStream, CancellationToken, Task> handle,
        Action<string> log)
    {
        this.handle = handle;
        this.log = log;
        listener = new(ip, port) { ExclusiveAddressUse = true };
        listener.Start();
        loop = Task.Run(Accept);
    }

    private async Task Accept()
    {
        var tasks = new List<Task>();
        try
        {
            while (!stopping.IsCancellationRequested)
            {
                var client = await listener.AcceptTcpClientAsync(stopping.Token);
                tasks.RemoveAll(t => t.IsCompleted);
                if (tasks.Count >= 16) client.Dispose();
                else tasks.Add(Serve(client));
            }
        }
        catch (OperationCanceledException) when (stopping.IsCancellationRequested) { }
        catch (Exception e) { if (!stopping.IsCancellationRequested) log(e.Message); }
        finally { await Task.WhenAll(tasks); }
    }

    private async Task Serve(TcpClient client)
    {
        using (client)
        using (var timeout = CancellationTokenSource.CreateLinkedTokenSource(stopping.Token))
        {
            timeout.CancelAfter(12000);
            try { await handle(client.GetStream(), timeout.Token); }
            catch (Exception e) when (e is IOException or OperationCanceledException or SocketException
                or CryptographicException or InvalidDataException) { /* Aborted or invalid peer. */ }
            catch (Exception e) { log(e.Message); }
        }
    }

    public async ValueTask DisposeAsync()
    {
        stopping.Cancel();
        listener.Stop();
        await loop;
        stopping.Dispose();
    }
}

internal sealed class DirectoryApi(int port)
{
    private volatile byte[] devices = [], status = [];

    public void Update(Settings settings)
    {
        var rows = settings.Devices.Select(d => new
        {
            d.Info.Name, d.Info.Port, d.Info.LocalIp, d.Info.RemoteIp, d.Info.Os, d.Info.Cpu,
            d.Info.Gpu, d.Info.RamBytes, d.Info.Encrypted, d.Info.NatOpen, d.HttpPort, d.Imported,
            d.State, d.LastSeen, connected = d.State == "Connected",
            targetIp = settings.UseRemote ? d.Info.RemoteIp : d.Info.LocalIp,
            httpUrl = settings.Http && d.State == "Connected" ? $"http://127.0.0.1:{d.HttpPort}" : null
        }).ToArray();
        devices = JsonSerializer.SerializeToUtf8Bytes(new { running = true, httpEnabled = settings.Http,
            settings.UseRemote, devices = rows }, Settings.Json);
        status = JsonSerializer.SerializeToUtf8Bytes(new { running = true, httpEnabled = settings.Http,
            settings.Encrypt, settings.UseRemote, deviceCount = rows.Length,
            connectedCount = rows.Count(r => r.connected) }, Settings.Json);
    }

    public async Task Handle(NetworkStream stream, CancellationToken token)
    {
        var buffer = new byte[8192];
        int used = 0;
        bool complete = false;
        while (used < buffer.Length)
        {
            int n = await stream.ReadAsync(buffer.AsMemory(used), token);
            if (n == 0) return;
            used += n;
            if (buffer.AsSpan(0, used).IndexOf("\r\n\r\n"u8) >= 0) { complete = true; break; }
        }
        var lines = Encoding.ASCII.GetString(buffer, 0, used).Split("\r\n");
        bool host = false, valid = false;
        foreach (string line in lines.Skip(1))
        {
            if (line == "") { valid = host && complete; break; }
            int split = line.IndexOf(':');
            if (split < 1 || line[..split].Trim().Equals("Origin", StringComparison.OrdinalIgnoreCase)) break;
            if (!line[..split].Trim().Equals("Host", StringComparison.OrdinalIgnoreCase)) continue;
            string value = line[(split + 1)..].Trim();
            if (host || (value != $"127.0.0.1:{port}" &&
                !value.Equals($"localhost:{port}", StringComparison.OrdinalIgnoreCase))) break;
            host = true;
        }
        byte[]? body = valid ? lines[0] switch
        {
            "GET /devices HTTP/1.1" => devices,
            "GET /status HTTP/1.1" => status,
            _ => null
        } : null;
        var result = body == null ? "404 Not Found" : "200 OK";
        body ??= "{}"u8.ToArray();
        string header = $"HTTP/1.1 {result}\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n" +
            $"Content-Length: {body.Length}\r\nConnection: close\r\n\r\n";
        await stream.WriteAsync(Encoding.ASCII.GetBytes(header), token);
        await stream.WriteAsync(body, token);
    }
}
