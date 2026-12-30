using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading.Tasks;

namespace AgentManager;

internal sealed class AsshClient
{
    private readonly Process process = new();
    private readonly bool http;
    private bool ready, started;
    private readonly Action<string> output, state;
    public Task Completion { get; private set; } = Task.CompletedTask;

    public static string Locate()
    {
        string name = OperatingSystem.IsWindows() ? "assh.exe" : "assh";
        string file = Path.Combine(AppContext.BaseDirectory, name);
        if (File.Exists(file)) return file;
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
        {
            if (!File.Exists(Path.Combine(dir.FullName, "AgentManager", "AgentManager.slnx"))) continue;
            file = Path.Combine(dir.FullName, "dist", name);
            if (File.Exists(file)) return file;
        }
        throw new FileNotFoundException($"Publish {name} alongside AgentManager or build it in the repository's dist folder.");
    }

    public AsshClient(string executable, Device device, Settings settings, string password,
        Action<string> output, Action<string> state)
    {
        this.output = output;
        this.state = state;
        http = settings.Http;
        var ip = device.TargetIp;
        if (!Report.IsIp(ip)) throw new InvalidOperationException("No usable IP address for this device.");
        if (settings.Encrypt != device.Info.Encrypted)
            throw new InvalidOperationException("Encryption setting differs from the server's last report.");
        var utf8 = new UTF8Encoding(false);
        var start = new ProcessStartInfo(executable)
        {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true, RedirectStandardInput = true,
            StandardInputEncoding = utf8, StandardOutputEncoding = utf8, StandardErrorEncoding = utf8
        };
        start.ArgumentList.Add(ip);
        start.ArgumentList.Add("-p");
        start.ArgumentList.Add(device.Info.Port.ToString());
        if (settings.Encrypt) start.ArgumentList.Add("--encrypt");
        if (http)
        {
            start.ArgumentList.Add("--http");
            start.ArgumentList.Add(device.HttpPort.ToString());
        }
        start.Environment["ASSH_PASSWORD"] = password;
        process.StartInfo = start;
        try { process.Start(); }
        catch { process.Dispose(); throw; }
        finally { start.Environment.Remove("ASSH_PASSWORD"); }
        Completion = Monitor();
    }

    private async Task ReadOutput(StreamReader reader)
    {
        char[] buffer = new char[4096];
        string prefix = "";
        int received = 0;
        while (true)
        {
            int n = await reader.ReadAsync(buffer.AsMemory());
            if (n == 0) break;
            // Yield periodically even if the pipe is always readable.
            received += n;
            if (received >= 65536) { received = 0; await Task.Delay(1); }
            string text = new(buffer, 0, n);
            output(text);
            if (started) continue;
            prefix += text;
            if (prefix.Contains(http ? "AgentSSH HTTP API: " : "assh> ", StringComparison.Ordinal))
            {
                started = ready = true;
                state("Connected");
            }
            if (prefix.Length > 256) prefix = prefix[^128..];
        }
    }

    private async Task ReadDiagnostics(StreamReader reader)
    {
        // Only native diagnostics signal a retry. Command stdout can contain
        // arbitrary text, including prompts and connection messages.
        while (await reader.ReadLineAsync() is { } line)
        {
            output(line + "\n");
            if (line is "AgentSSH: reconnecting in 5 seconds." or "AgentSSH: reconnected.")
            {
                bool connected = line == "AgentSSH: reconnected.";
                if (started && connected == ready) continue;
                started = true;
                ready = connected;
                state(connected ? "Connected" : "Reconnecting");
            }
        }
    }

    private async Task Monitor()
    {
        try
        {
            await Task.WhenAll(ReadOutput(process.StandardOutput), ReadDiagnostics(process.StandardError),
                process.WaitForExitAsync());
            state(process.ExitCode == 0 ? "Closed" : "Disconnected");
        }
        catch (Exception e) { output(e.Message + "\n"); state("Failed"); }
        finally { process.Dispose(); }
    }

    public async Task Send(string command)
    {
        if (http || !ready || Completion.IsCompleted) return;
        if (command.IndexOfAny(['\r', '\n', '\0']) >= 0 || Encoding.UTF8.GetByteCount(command) > 4096)
            throw new InvalidDataException("Enter one command of up to 4096 UTF-8 bytes.");
        output(command + "\n");
        await process.StandardInput.WriteLineAsync(command);
        await process.StandardInput.FlushAsync();
    }

    public void Stop()
    {
        if (Completion.IsCompleted) return;
        try { process.Kill(); }
        catch (InvalidOperationException) { }
    }
}
