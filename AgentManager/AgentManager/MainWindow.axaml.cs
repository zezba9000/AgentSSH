using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Input.Platform;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Platform.Storage;
using Avalonia.Threading;

namespace AgentManager;

public partial class MainWindow : Window
{
    private readonly Settings settings;
    private readonly CancellationTokenSource lifetime = new();
    private readonly ConsolePane log = new(false);
    private readonly List<AsshClient> clients = [];
    private readonly HashSet<string> removed = new(StringComparer.OrdinalIgnoreCase);
    private CancellationTokenSource? scan;
    private DirectoryServer? server;
    private DirectoryApi? api;
    private ShareService? share;
    private Task shareOperation = Task.CompletedTask, stopping = Task.CompletedTask;
    private bool locked, busy, closing, closed, loading = true;
    private string publicIp = "";
    private string? sessionPassword;
    private string saveFile = Settings.FileName;
    private Device? Selected => Devices.SelectedItem as Device;
    private bool Sharing => busy || share != null;

    public MainWindow()
    {
        InitializeComponent();
        Tabs.Items.Add(new TabItem { Header = "Activity", Content = log });
        Tabs.SelectedIndex = 0;
        try { settings = Settings.LoadCurrent(); }
        catch (Exception e)
        {
            settings = new();
            Log("Cannot read settings. " + e.Message);
            saveFile = Settings.FileName + ".recovered";
            Log("Original settings preserved. Saving this session to " + saveFile);
        }
        HttpStart.Text = settings.HttpStart.ToString();
        ApiPort.Text = settings.ApiPort.ToString();
        SharePort.Text = settings.SharePort.ToString();
        Encrypt.IsChecked = settings.Encrypt;
        Http.IsChecked = settings.Http;
        Devices.ItemsSource = settings.Devices;
        Devices.SelectionChanged += (_, _) => Selection();
        if (settings.Devices.Count != 0) Devices.SelectedIndex = 0;
        foreach (var box in new[] { HttpStart, ApiPort, SharePort, DevicePort })
            box.TextChanged += (_, _) => ReadSettings();
        foreach (var box in new[] { Http, Encrypt })
            box.IsCheckedChanged += (_, _) => ReadSettings();
        Broadcast.IsCheckedChanged += (_, _) => ChangeScan();
        StartButton.Click += async (_, _) => await Start();
        StopButton.Click += async (_, _) => await (stopping = Stop());
        ShareButton.Click += async (_, _) => await (shareOperation = ToggleShare());
        CopyAddress.Click += async (_, _) => await CopyShareAddress();
        ConnectButton.Click += async (_, _) => await Import();
        SaveButton.Click += async (_, _) => await DeviceFile(save: true);
        LoadButton.Click += async (_, _) => await DeviceFile(save: false);
        DeleteButton.Click += (_, _) => { if (Selected != null) Remove([Selected]); };
        ClearButton.Click += async (_, _) =>
        {
            if (await Dialogs.Ask(this, "Clear devices", "Remove every saved device and HTTP port assignment?",
                "Clear", password: false) != null) Remove(settings.Devices.ToArray());
        };
        loading = false;
        Selection();
        Refresh();
        Opened += async (_, _) => await Lookup();
        Closing += async (_, e) =>
        {
            if (closed) return;
            e.Cancel = true;
            if (closing) return;
            closing = true;
            IsEnabled = false;
            lifetime.Cancel();
            scan?.Cancel();
            Save();
            await Task.Yield();
            await stopping;
            await Stop();
            await shareOperation;
            await EndShare();
            closed = true;
            Close();
        };
    }

    private async Task Lookup()
    {
        try
        {
            var ips = Discovery.Interfaces().Select(i => i.Local.ToString()).ToArray();
            LocalLabel.Text = "Local IP   " + (ips.FirstOrDefault() ?? "Unavailable");
            ToolTip.SetTip(LocalLabel, string.Join("\n", ips));
            publicIp = await Task.Run(() => Discovery.PublicIpAsync(lifetime.Token));
            RemoteLabel.Text = publicIp;
            UpdateShareAddress();
            if (!locked || server != null) SyncAddresses();
        }
        catch (Exception e)
        {
            RemoteLabel.Text = "Unavailable";
            Log("Public address lookup failed. " + e.Message);
        }
    }

    private void SyncAddresses()
    {
        foreach (var d in settings.Devices.Where(d => !d.Imported))
        {
            if (server != null && d.UseRemote && d.State != "Next start") continue;
            d.Info = d.Info with { RemoteIp = publicIp };
            d.Refresh();
        }
        share?.Update(settings);
        api?.Update(settings);
    }

    private void Log(string message)
    {
        if (!Dispatcher.UIThread.CheckAccess()) { Dispatcher.UIThread.Post(() => Log(message)); return; }
        Notice.Text = message;
        ToolTip.SetTip(Notice, message);
        log.Append($"[{DateTime.Now:HH:mm:ss}] {message}\n");
    }

    private static int Port(TextBox box) =>
        int.TryParse(box.Text, out var n) && n is >= 1 and <= 65535 ? n : 0;

    private void ReadSettings()
    {
        if (loading || locked) return;
        if (Port(HttpStart) != 0) settings.HttpStart = Port(HttpStart);
        if (Port(ApiPort) != 0) settings.ApiPort = Port(ApiPort);
        if (Port(SharePort) != 0) settings.SharePort = Port(SharePort);
        settings.Http = Http.IsChecked == true;
        settings.Encrypt = Encrypt.IsChecked == true;
        if (Selected is { } d && Port(DevicePort) != 0 && d.HttpPort != Port(DevicePort))
        {
            d.HttpPort = Port(DevicePort);
            d.Refresh();
        }
    }

    private void Validate()
    {
        ReadSettings();
        if (Port(HttpStart) == 0 || Port(ApiPort) == 0 || Port(SharePort) == 0 ||
            Selected != null && Port(DevicePort) == 0)
            throw new InvalidOperationException("Enter a port number between 1 and 65535.");
        settings.ValidatePorts();
    }

    private void Save()
    {
        ReadSettings();
        try { settings.Save(saveFile); }
        catch (Exception e) { Log("Could not save settings. " + e.Message); }
    }

    private void Selection()
    {
        DevicePort.Text = Selected?.HttpPort.ToString() ?? "";
        Refresh();
    }

    private void Refresh()
    {
        var selected = Selected;
        var count = settings.Devices.Count;
        CountLabel.Text = $"Devices   {count}";
        Empty.IsVisible = count == 0;
        Hardware.Text = selected == null ? "Select a device to see its hardware and last report." :
            $"{(selected.Imported ? "Remote" : "LAN")}   ·   {selected.Info.Os}   ·   {selected.Info.Cpu}   ·   " +
            $"{selected.Info.Gpu}   ·   {selected.Memory}   ·   Last seen {selected.LastSeen.LocalDateTime:g}";
        ToolTip.SetTip(Hardware, Hardware.Text);
        bool editable = !locked && !Sharing;
        Options.IsEnabled = Broadcast.IsEnabled = ConnectButton.IsEnabled = editable;
        Broadcast.Content = Sharing && Broadcast.IsChecked == true ? "Broadcast paused" : "Broadcast";
        Devices.Classes.Set("locked", !editable);
        StartButton.IsEnabled = !locked && !busy;
        StopButton.IsEnabled = server != null;
        DevicePort.IsEnabled = DeleteButton.IsEnabled = selected != null && editable;
        ClearButton.IsEnabled = count != 0 && editable;
        SaveButton.IsEnabled = LoadButton.IsEnabled = editable;
        SharePort.IsEnabled = HttpStart.IsEnabled = editable;
        ShareButton.IsEnabled = !busy && (!locked || server != null || share != null);
        ShareButton.Content = share == null ? "Remote Share" : "Stop Sharing";
        UpdateShareAddress();
        Status.Text = api == null ? "Stopped" :
            $"{settings.Devices.Count(d => d.State == "Connected")} connected   ·   HTTP  127.0.0.1:{settings.ApiPort}";
        api?.Update(settings);
    }

    private static string Key(Report info) => $"{info.Name}:{info.Port}";

    private static readonly FilePickerFileType DeviceFileType = new("AgentManager device list")
    {
        Patterns = ["*.json"], MimeTypes = ["application/json"], AppleUniformTypeIdentifiers = ["public.json"]
    };

    private async Task DeviceFile(bool save)
    {
        if (locked || Sharing) return;
        ReadSettings();
        locked = true;
        scan?.Cancel();
        Refresh();
        try
        {
            if (save)
            {
                Validate();
                var data = settings.ExportDevices();
                using var file = await StorageProvider.SaveFilePickerAsync(new FilePickerSaveOptions
                {
                    Title = "Save device list", SuggestedFileName = "devices.json", DefaultExtension = "json",
                    FileTypeChoices = [DeviceFileType], ShowOverwritePrompt = true
                });
                if (file == null) return;
                await using (var stream = await file.OpenWriteAsync())
                {
                    if (stream.CanSeek) stream.SetLength(0);
                    await stream.WriteAsync(data);
                }
                Log($"Saved {settings.Devices.Count} devices to {file.Name}.");
            }
            else
            {
                var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
                {
                    Title = "Load device list", FileTypeFilter = [DeviceFileType], AllowMultiple = false
                });
                using var file = files.FirstOrDefault();
                if (file == null) return;
                await using var stream = await file.OpenReadAsync();
                int count = await settings.LoadDevices(stream, lifetime.Token);
                int selected = Devices.SelectedIndex;
                Devices.ItemsSource = settings.Devices;
                HttpStart.Text = settings.HttpStart.ToString();
                if (settings.Devices.Count > 0) Devices.SelectedIndex = Math.Max(0, selected);
                foreach (var d in settings.Devices.Where(d => !d.Imported)) removed.Remove(Key(d.Info));
                Selection();
                Log($"Loaded {count} devices from {file.Name}.");
                Save();
            }
        }
        catch (Exception e) { Log($"Could not {(save ? "save" : "load")} device list. {e.Message}"); }
        finally { locked = false; Scan(); Refresh(); }
    }

    private void Remove(Device[] devices)
    {
        foreach (var d in devices)
        {
            if (!d.Imported) removed.Add(Key(d.Info));
            settings.Devices.Remove(d);
        }
        share?.Update(settings);
        Selection();
        Save();
    }

    private void ChangeScan()
    {
        removed.Clear();
        Scan();
    }

    private async void Scan()
    {
        scan?.Cancel();
        if (Broadcast.IsChecked != true || Sharing || (locked && server == null) || closing) return;
        using var current = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
        scan = current;
        try
        {
            await Discovery.Run(report =>
            {
                if (current.IsCancellationRequested || Sharing || removed.Contains(Key(report))) return;
                // A fresh broadcast must never redirect an approved session.
                string remoteIp = publicIp;
                if (server != null)
                {
                    var existing = settings.Devices.FirstOrDefault(d => !d.Imported &&
                        Key(d.Info).Equals(Key(report), StringComparison.OrdinalIgnoreCase));
                    if (existing != null && existing.Info.LocalIp != report.LocalIp) return;
                    if (existing is { UseRemote: true } && existing.State != "Next start")
                        remoteIp = existing.Info.RemoteIp;
                }
                int before = settings.Devices.Count;
                var d = settings.Merge(report with { RemoteIp = remoteIp }, false);
                if (Selected == null) Devices.SelectedItem = d;
                if (settings.Devices.Count != before)
                {
                    if (server != null) { d.State = "Next start"; d.Refresh(); }
                    Log($"Found {report.Name} at {report.LocalIp}:{report.Port}.");
                }
                Refresh();
                share?.Update(settings);
            }, Log, current.Token);
        }
        catch (OperationCanceledException) when (current.IsCancellationRequested) { }
        catch (Exception e) { Log(e.Message); if (scan == current) Broadcast.IsChecked = false; }
        finally { if (scan == current) scan = null; }
    }

    private async Task Start()
    {
        try
        {
            Validate();
            locked = true;
            Scan();
            Refresh();
            Save();
            var enabled = settings.EnabledDevices.ToArray();
            string? executable = enabled.Length == 0 ? null : AsshClient.Locate();
            string password = "";
            if (executable != null)
            {
                var hosts = enabled.Select(d =>
                    $"{d.Info.Name}   {d.TargetIp}:{d.Info.Port}");
                var reply = await Dialogs.Ask(this, "Start sessions",
                    (settings.Encrypt ? "ENC1 enabled." : "Cleartext mode sends your password and commands unencrypted.") +
                    " Verify these destinations before using the shared password.\n\n" + string.Join("\n", hosts), "Start");
                if (reply == null) return;
                password = reply.Password;
            }
            var directory = new DirectoryApi(settings.ApiPort);
            directory.Update(settings);
            server = new(IPAddress.Loopback, settings.ApiPort, directory.Handle, Log);
            api = directory;
            sessionPassword = password;
            foreach (var device in enabled) AddDeviceTab(device, executable!);
            Tabs.SelectedIndex = enabled.Length > 0 ? 1 : 0;
            Scan();
            Log(settings.Http && enabled.Length != 0 ? "HTTP bridges enabled. Session tabs are read-only." : "Directory API started.");
        }
        catch (Exception e) { Log(e.Message); }
        finally
        {
            if (server == null) { locked = false; SyncAddresses(); Scan(); }
            Refresh();
        }
    }

    private void AddDeviceTab(Device device, string executable)
    {
        // Freeze the destination approved in the password dialog across discovery updates.
        var target = new Device { Info = device.Info, UseRemote = device.UseRemote, HttpPort = device.HttpPort };
        var listener = server;
        var pane = new ConsolePane(!settings.Http);
        var retry = new Button
        {
            Classes = { "reconnect" },
            Content = new PathIcon { Data = Geometry.Parse(
                "M21 3V11H13L16.9 7.1A7 7 0 1 0 18.8 14H21.9A10 10 0 1 1 19 5Z") }
        };
        AutomationProperties.SetName(retry, $"Reconnect {device.Info.Name}");
        ToolTip.SetTip(retry, $"Restart the client for {device.Info.Name} and interrupt any running commands");
        var header = new StackPanel
        {
            Orientation = Orientation.Horizontal, Spacing = 6,
            Children = { new TextBlock { Text = device.TabTitle }, retry }
        };
        var tab = new TabItem { Classes = { "device" }, Header = header, Content = pane };
        ToolTip.SetTip(tab, device.Info.Name);
        Tabs.Items.Add(tab);

        void State(string status)
        {
            device.State = status;
            device.Refresh();
            pane.Ready(status == "Connected");
            Refresh();
        }

        void Launch()
        {
            if (server != listener || closing || sessionPassword == null) return;
            State("Connecting");
            try
            {
                pane.Client = new AsshClient(executable, target, settings, sessionPassword, pane.Append, State);
                clients.Add(pane.Client);
            }
            catch (Exception e)
            {
                pane.Append(e.Message + "\n");
                State("Failed");
            }
        }

        retry.Click += async (_, e) =>
        {
            e.Handled = true;
            if (!retry.IsEnabled || server != listener || closing) return;
            retry.IsEnabled = false;
            try
            {
                pane.Append("\nRestarting this client…\n");
                State("Reconnecting");
                if (pane.Client is { } old)
                {
                    old.Stop();
                    // Wait for the old HTTP listener and its output callbacks to finish.
                    await old.Completion;
                    clients.Remove(old);
                    pane.Client = null;
                }
                Launch();
            }
            catch (Exception error) { pane.Append(error.Message + "\n"); State("Failed"); }
            finally { retry.IsEnabled = true; }
        };
        Launch();
    }

    private async Task Stop()
    {
        if (server == null) return;
        var listener = server;
        sessionPassword = null;
        scan?.Cancel();
        server = null;
        api = null;
        Refresh();
        foreach (var client in clients) client.Stop();
        await listener.DisposeAsync();
        await Task.WhenAll(clients.Select(c => c.Completion));
        clients.Clear();
        Tabs.SelectedIndex = 0;
        while (Tabs.Items.Count > 1) Tabs.Items.RemoveAt(Tabs.Items.Count - 1);
        foreach (var device in settings.Devices) { device.State = "Idle"; device.Refresh(); }
        locked = false;
        SyncAddresses();
        Scan();
        Refresh();
        Log("Sessions and directory API stopped.");
    }

    private void UpdateShareAddress()
    {
        ShareStatus.IsVisible = share != null;
        CopyAddress.IsVisible = share != null && publicIp.Length != 0;
        ShareAddress.Text = publicIp.Length == 0 ? $"TCP port {settings.SharePort}" : $"{publicIp}:{settings.SharePort}";
    }

    private async Task CopyShareAddress()
    {
        if (share == null || publicIp.Length == 0) return;
        try
        {
            if (Clipboard == null) throw new InvalidOperationException("Clipboard unavailable.");
            await Clipboard.SetTextAsync(ShareAddress.Text);
            Log("Share address copied.");
        }
        catch (Exception e) { Log("Could not copy share address. " + e.Message); }
    }

    private async Task Import()
    {
        var reply = await Dialogs.Ask(this, "Remote Connect", "Paste the share address and enter the sharing password.",
            "Connect", remotePort: settings.SharePort);
        if (reply == null) return;
        locked = true;
        Scan();
        Refresh();
        try
        {
            var list = await RemoteDirectory.Fetch(reply.Host, reply.Port, reply.Password, lifetime.Token);
            foreach (var report in list) settings.Merge(report, true);
            if (Devices.SelectedIndex < 0 && settings.Devices.Count != 0) Devices.SelectedIndex = 0;
            Log($"Received {list.Length} device reports. New remote devices use their public IP.");
            Save();
        }
        catch (Exception e) { Log("Remote Connect failed. " + e.Message); }
        finally { locked = false; SyncAddresses(); Scan(); Refresh(); }
    }

    private async Task ToggleShare()
    {
        busy = true;
        scan?.Cancel();
        Refresh();
        try
        {
            if (share != null) { await EndShare(); return; }
            Validate();
            var reply = await Dialogs.Ask(this, "Remote Share",
                "Use a dedicated, long sharing password. Only the local device directory will be shared. " +
                $"AgentManager will request TCP port {settings.SharePort} on your router.", "Share", confirm: true);
            if (reply == null) return;
            Log("Opening the sharing port…");
            share = await ShareService.Open(settings.SharePort, reply.Password, settings, Log,
                error => Dispatcher.UIThread.Post(() =>
                {
                    Log("Share renewal failed. " + error);
                    if (!closing && share != null) shareOperation = ToggleShare();
                }), lifetime.Token);
            Log("Remote Share started.");
        }
        catch (Exception e) { Log("Remote Share failed. " + e.Message); }
        finally { busy = false; Scan(); Refresh(); }
    }

    private async Task EndShare()
    {
        if (share == null) return;
        var current = share;
        share = null;
        try { await current.DisposeAsync(); Log("Remote Share stopped."); }
        catch (Exception e) { Log("Could not confirm share port removal. " + e.Message); }
    }
}
