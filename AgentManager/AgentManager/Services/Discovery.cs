using System;
using System.Collections.Generic;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Open.Nat;

namespace AgentManager;

internal static class Discovery
{
    internal static IEnumerable<(IPAddress Local, IPAddress Broadcast)> Interfaces()
    {
        foreach (var adapter in NetworkInterface.GetAllNetworkInterfaces())
        {
            if (adapter.OperationalStatus != OperationalStatus.Up ||
                adapter.NetworkInterfaceType is NetworkInterfaceType.Loopback or NetworkInterfaceType.Tunnel) continue;
            foreach (var ip in adapter.GetIPProperties().UnicastAddresses)
            {
                if (ip.Address.AddressFamily != AddressFamily.InterNetwork || ip.PrefixLength is < 1 or > 30) continue;
                var addr = ip.Address.GetAddressBytes();
                var mask = ip.IPv4Mask.GetAddressBytes();
                for (int i = 0; i < 4; i++) addr[i] |= (byte)~mask[i];
                yield return (ip.Address, new IPAddress(addr));
            }
        }
    }

    public static async Task<string> PublicIpAsync(CancellationToken token)
    {
        try
        {
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
            timeout.CancelAfter(4000);
            var router = await new NatDiscoverer().DiscoverDeviceAsync(PortMapper.Pmp | PortMapper.Upnp, timeout);
            var ip = await router.GetExternalIPAsync().WaitAsync(TimeSpan.FromSeconds(5), token);
            if (Report.IsIp(ip.ToString()) && !IPAddress.IsLoopback(ip))
            {
                var b = ip.GetAddressBytes();
                if (!(b[0] == 10 || b[0] == 192 && b[1] == 168 || b[0] == 172 && b[1] is >= 16 and <= 31
                    || b[0] == 100 && b[1] is >= 64 and <= 127)) return ip.ToString();
            }
        }
        catch (Exception) when (!token.IsCancellationRequested) { /* Router unavailable. */ }
        using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(6), MaxResponseContentBufferSize = 128 };
        var text = (await http.GetStringAsync("https://api.ipify.org", token)).Trim();
        return Report.IsIp(text) ? text : throw new HttpRequestException("No public IPv4 address returned.");
    }

    public static Report? Parse(UdpReceiveResult reply, string nonce)
    {
        if (reply.Buffer.Length > 1024 || reply.RemoteEndPoint.Port != 2222) return null;
        var f = Encoding.UTF8.GetString(reply.Buffer).Split('\t');
        if (f.Length != 11 || f[0] != "ASSH-DEVICE/1" || f[1] != nonce ||
            f[2] != reply.RemoteEndPoint.Address.ToString() || !int.TryParse(f[3], out var port)
            || f[4] is not ("0" or "1") || f[5] is not ("0" or "1") || !ulong.TryParse(f[6], out var ram)) return null;
        var info = new Report(f[7], port, f[2], "", f[8], f[9], f[10], ram, f[4] == "1", f[5] == "1");
        return info.Valid() ? info : null;
    }

    private static async Task Probe(IPAddress local, IPAddress broadcast, Action<Report> found,
        Action<string> log, CancellationToken token)
    {
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(2000);
        try
        {
            using var socket = new UdpClient(new IPEndPoint(local, 0)) { EnableBroadcast = true };
            var nonce = Convert.ToHexString(RandomNumberGenerator.GetBytes(16));
            await socket.SendAsync(Encoding.ASCII.GetBytes("ASSH-DISCOVER/1 " + nonce),
                new IPEndPoint(broadcast, 2222), timeout.Token);
            while (!timeout.IsCancellationRequested)
                if (Parse(await socket.ReceiveAsync(timeout.Token), nonce) is { } info) found(info);
        }
        catch (OperationCanceledException) when (timeout.IsCancellationRequested) { }
        catch (SocketException e) { log($"{local} — {e.Message}"); }
    }

    public static async Task Run(Action<Report> found, Action<string> log, CancellationToken token)
    {
        using var timer = new PeriodicTimer(TimeSpan.FromSeconds(5));
        do
        {
            await Task.WhenAll(Interfaces().Select(i => Probe(i.Local, i.Broadcast, found, log, token)));
        } while (await timer.WaitForNextTickAsync(token));
    }
}
