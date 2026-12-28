using System;
using System.Net;
using System.Threading;
using System.Threading.Tasks;
using Reign;

namespace AgentManager;

internal sealed class ShareService : IAsyncDisposable
{
    private readonly RemoteDirectory directory;
    private readonly DirectoryServer server;
    private readonly CancellationTokenSource stop = new();
    private OpenedNATDevice? mapping;
    private Task renewal = Task.CompletedTask;

    private ShareService(int port, RemoteDirectory directory, Action<string> log)
    {
        this.directory = directory;
        server = new(IPAddress.Any, port, directory.Handle, log);
    }

    public void Update(Settings settings) => directory.Update(settings);

    public static async Task<ShareService> Open(int port, string password, Settings settings,
        Action<string> log, Action<string> failed, CancellationToken token)
    {
        var directory = await Task.Run(() => new RemoteDirectory(password), token);
        ShareService share;
        try { share = new(port, directory, log); }
        catch { directory.Dispose(); throw; }
        try
        {
            share.Update(settings);
            var map = await NATUtils.OpenPortAsync(true, false, port, 3600, "AgentManager Directory", token);
            share.mapping = map;
            if (map.PublicTcpPort != port) throw new InvalidOperationException("Router returned a different share port.");
            token.ThrowIfCancellationRequested();
            share.renewal = share.Renew(map, failed);
            return share;
        }
        catch { await share.DisposeAsync(); throw; }
    }

    private async Task Renew(OpenedNATDevice map, Action<string> failed)
    {
        try
        {
            while (map.TcpLeaseSeconds > 0)
            {
                await Task.Delay(TimeSpan.FromSeconds(map.TcpLeaseSeconds / 2.0), stop.Token);
                var request = new global::Open.Nat.Mapping(global::Open.Nat.Protocol.Tcp, map.port, map.port, 3600, "AgentManager Directory");
                await map.device.CreatePortMapAsync(request);
                map.PublicTcpPort = request.PublicPort;
                map.TcpLeaseSeconds = request.Lifetime;
                if (request.PublicPort != map.port) throw new InvalidOperationException("Share port changed.");
            }
        }
        catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        catch (Exception e) { if (!stop.IsCancellationRequested) failed(e.Message); }
    }

    public async ValueTask DisposeAsync()
    {
        stop.Cancel();
        await server.DisposeAsync();
        directory.Dispose();
        await renewal;
        stop.Dispose();
        if (mapping != null) await NATUtils.ClosePortAsync(mapping);
    }
}
