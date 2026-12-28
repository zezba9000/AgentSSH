using System;
using System.Buffers.Binary;
using System.IO;
using System.Linq;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace AgentManager;

// One authenticated directory snapshot per TCP connection. Both parties
// contribute fresh randomness. No password or device credentials go on the wire.
internal sealed class RemoteDirectory : IDisposable
{
    private const int MaxBytes = 1024 * 1024;
    private static ReadOnlySpan<byte> Version => "AHD1"u8;
    private readonly byte[] salt = RandomNumberGenerator.GetBytes(16);
    private readonly byte[] master;
    private volatile byte[] snapshot = "[]"u8.ToArray();

    public RemoteDirectory(string password) => master = Key(password, salt);
    private static byte[] Key(string secret, ReadOnlySpan<byte> salt)
    {
        ArgumentException.ThrowIfNullOrEmpty(secret);
        return Rfc2898DeriveBytes.Pbkdf2(secret, salt, 600000, HashAlgorithmName.SHA256, 32);
    }

    public void Update(Settings settings)
    {
        snapshot = JsonSerializer.SerializeToUtf8Bytes(settings.Devices.Where(d => !d.Imported)
            .Select(d => d.Info), Settings.Json);
    }

    public void Dispose() => CryptographicOperations.ZeroMemory(master);

    // Transcript: version, share salt, server challenge and client challenge.
    // One half of the HMAC is the client's proof, the other is a one-use AES key.
    public async Task Handle(NetworkStream stream, CancellationToken token)
    {
        var transcript = new byte[84];
        Version.CopyTo(transcript);
        salt.CopyTo(transcript, 4);
        RandomNumberGenerator.Fill(transcript.AsSpan(20, 32));
        await stream.WriteAsync(transcript.AsMemory(0, 52), token);
        await stream.ReadExactlyAsync(transcript.AsMemory(52), token);
        var proof = new byte[32];
        await stream.ReadExactlyAsync(proof, token);
        var keys = HMACSHA512.HashData(master, transcript);
        try
        {
            if (!CryptographicOperations.FixedTimeEquals(proof, keys.AsSpan(0, 32))) return;
            var data = snapshot;
            if (data.Length > MaxBytes) throw new InvalidDataException("Directory exceeds 1 MiB.");
            var packet = new byte[32 + data.Length];
            BinaryPrimitives.WriteInt32BigEndian(packet, data.Length);
            RandomNumberGenerator.Fill(packet.AsSpan(4, 12));
            using var aes = new AesGcm(keys.AsSpan(32), 16);
            aes.Encrypt(packet.AsSpan(4, 12), data, packet.AsSpan(32), packet.AsSpan(16, 16), transcript);
            await stream.WriteAsync(packet, token);
        }
        finally { CryptographicOperations.ZeroMemory(keys); }
    }

    public static async Task<Report[]> Fetch(string host, int port, string password, CancellationToken token)
    {
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(15000);
        token = timeout.Token;
        using var client = new TcpClient();
        await client.ConnectAsync(host, port, token).ConfigureAwait(false);
        using var stream = client.GetStream();
        var transcript = new byte[84];
        await stream.ReadExactlyAsync(transcript.AsMemory(0, 52), token).ConfigureAwait(false);
        if (!transcript.AsSpan(0, 4).SequenceEqual(Version)) throw new InvalidDataException("Unknown share version.");
        RandomNumberGenerator.Fill(transcript.AsSpan(52));
        var master = Key(password, transcript.AsSpan(4, 16));
        var keys = HMACSHA512.HashData(master, transcript);
        CryptographicOperations.ZeroMemory(master);
        try
        {
            await stream.WriteAsync(transcript.AsMemory(52), token);
            await stream.WriteAsync(keys.AsMemory(0, 32), token);
            var header = new byte[32];
            await stream.ReadExactlyAsync(header, token);
            int length = BinaryPrimitives.ReadInt32BigEndian(header);
            if (length is < 2 or > MaxBytes) throw new InvalidDataException("Invalid directory size.");
            byte[] ciphertext = new byte[length], data = new byte[length];
            await stream.ReadExactlyAsync(ciphertext, token);
            using var aes = new AesGcm(keys.AsSpan(32), 16);
            aes.Decrypt(header.AsSpan(4, 12), ciphertext, header.AsSpan(16), data, transcript);
            var list = JsonSerializer.Deserialize<Report[]>(data, Settings.Json);
            if (list == null || list.Any(r => r?.Valid() != true)) throw new InvalidDataException("Invalid report.");
            return list;
        }
        catch (EndOfStreamException) { throw new InvalidDataException("Share closed. Check your password."); }
        finally { CryptographicOperations.ZeroMemory(keys); }
    }
}
