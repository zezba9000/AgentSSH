using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading;
using System.Threading.Tasks;

namespace AgentManager;

internal sealed record Report(string Name, int Port, string LocalIp, string RemoteIp,
    string Os, string Cpu, string Gpu, ulong RamBytes, bool Encrypted, bool NatOpen)
{
    public static bool IsIp(string? value) => IPAddress.TryParse(value, out var ip)
        && ip.AddressFamily == AddressFamily.InterNetwork && ip.ToString() == value
        && ip.GetAddressBytes()[0] is > 0 and < 224;

    public bool Valid() => Port is > 0 and <= 65535 && IsIp(LocalIp)
        && (RemoteIp == "" || IsIp(RemoteIp)) && !string.IsNullOrWhiteSpace(Name)
        && new[] { Name, Os, Cpu, Gpu }.All(s => s != null && s.Length <= 192 && !s.Any(char.IsControl));
}

internal sealed class Device : INotifyPropertyChanged
{
    private bool? useRemote;
    private bool enabled = true;
    private string state = "Idle";
    public required Report Info { get; set; }
    public bool Imported { get; set; }
    public bool Enabled
    {
        get => enabled;
        set
        {
            if (enabled == value) return;
            enabled = value;
            Refresh();
        }
    }
    public bool UseRemote
    {
        // Older saved devices have no per-device preference.
        get => useRemote ?? Imported;
        set
        {
            useRemote = value;
            Refresh();
        }
    }
    [JsonIgnore] public string TargetIp => UseRemote ? Info.RemoteIp : Info.LocalIp;
    public int HttpPort { get; set; }
    public DateTimeOffset LastSeen { get; set; }
    [JsonIgnore] public string State { get => Enabled ? state : "Disabled"; set => state = value; }
    [JsonIgnore]
    public string TabTitle
    {
        get
        {
            const int limit = 6;
            var name = new StringInfo(Info.Name);
            return name.LengthInTextElements > limit ? name.SubstringByTextElements(0, limit) + "..." : Info.Name;
        }
    }
    [JsonIgnore] public string Mode => (Info.Encrypted ? "ENC1" : "Plain") + (Info.NatOpen ? " / NAT" : "");
    [JsonIgnore] public string Memory => Info.RamBytes == 0 ? "Unknown" : $"{Info.RamBytes / 1073741824d:0.#} GiB";
    public event PropertyChangedEventHandler? PropertyChanged;
    public void Refresh() => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(null));
}

internal sealed class Settings
{
    public int ApiPort { get; set; } = 8080;
    public int SharePort { get; set; } = 8081;
    public int HttpStart { get; set; } = 8082;
    public bool Http { get; set; }
    public bool Encrypt { get; set; }
    public ObservableCollection<Device> Devices { get; set; } = [];
    [JsonIgnore] public IEnumerable<Device> EnabledDevices => Devices.Where(d => d.Enabled);

    public static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private static string DataRoot => Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
    public static string FileName => Path.Combine(DataRoot, "AgentManager", "settings.json");

    public static Settings LoadCurrent()
    {
        // Read the old directory only on first launch. Save exclusively under the new name.
        return Load(File.Exists(FileName) ? FileName : Path.Combine(DataRoot, "AgentHost", "settings.json"));
    }

    public static Settings Load(string file)
    {
        if (!File.Exists(file)) return new();
        var settings = JsonSerializer.Deserialize<Settings>(File.ReadAllBytes(file), Json);
        if (settings?.Devices == null || settings.HttpStart is < 1 or > 65535 || settings.Devices.Any(d => d?.Info?.Valid() != true))
            throw new InvalidDataException("Invalid device settings.");
        return settings;
    }

    public void Save(string file)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(file)!);
        File.WriteAllBytes(file + ".tmp", JsonSerializer.SerializeToUtf8Bytes(this, Json));
        File.Move(file + ".tmp", file, true);
    }

    // Portable lists omit manager-wide options, credentials and live session state.
    private sealed record DeviceList(int HttpStart, Device[] Devices);
    private static readonly JsonSerializerOptions ListJson = new(Json) { WriteIndented = true };

    public byte[] ExportDevices()
    {
        ValidatePorts();
        return JsonSerializer.SerializeToUtf8Bytes(new DeviceList(HttpStart, Devices.ToArray()), ListJson);
    }

    public async Task<int> LoadDevices(Stream stream, CancellationToken token)
    {
        var list = await JsonSerializer.DeserializeAsync<DeviceList>(stream, Json, token);
        if (list?.Devices == null || list.HttpStart is < 1 or > 65535 ||
            list.Devices.Any(d => d?.Info?.Valid() != true))
            throw new InvalidDataException("Invalid device list.");

        // Stage replacements before validating, so two devices can exchange ports.
        static string Key(Device d) => $"{d.Imported}:{d.Info.Port}:{d.Info.Name}";
        var merged = new ObservableCollection<Device>(Devices);
        var positions = Devices.Select((d, i) => (d, i))
            .ToDictionary(pair => Key(pair.d), pair => pair.i, StringComparer.OrdinalIgnoreCase);
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var d in list.Devices)
        {
            var key = Key(d);
            if (!seen.Add(key)) throw new InvalidDataException($"Duplicate device {d.Info.Name}:{d.Info.Port}.");
            if (positions.TryGetValue(key, out int index)) merged[index] = d;
            else merged.Add(d);
        }
        ValidatePorts(merged);
        token.ThrowIfCancellationRequested();
        Devices = merged;
        HttpStart = list.HttpStart;
        return list.Devices.Length;
    }

    public Device Merge(Report info, bool imported)
    {
        if (!info.Valid()) throw new InvalidDataException("Invalid device report.");
        var device = Devices.FirstOrDefault(d => d.Imported == imported && d.Info.Port == info.Port
            && string.Equals(d.Info.Name, info.Name, StringComparison.OrdinalIgnoreCase));
        if (device == null)
        {
            var port = HttpStart;
            while (port <= 65535 && (port == ApiPort || port == SharePort || Devices.Any(d => d.HttpPort == port))) port++;
            if (port is < 1 or > 65535) throw new InvalidOperationException("No HTTP ports left. Change the range start.");
            device = new() { Info = info, HttpPort = port, Imported = imported };
            Devices.Add(device);
        }
        device.Info = info;
        device.LastSeen = DateTimeOffset.UtcNow;
        device.Refresh();
        return device;
    }

    public void ValidatePorts() => ValidatePorts(Devices);

    private void ValidatePorts(IEnumerable<Device> devices)
    {
        var ports = new HashSet<int>();
        foreach (var port in devices.Select(d => d.HttpPort).Append(ApiPort).Append(SharePort))
            if (port is < 1 or > 65535 || !ports.Add(port))
                throw new InvalidOperationException($"Invalid or duplicate service port {port}.");
    }
}
