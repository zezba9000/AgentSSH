using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Styling;

namespace AgentManager;

internal static class Dialogs
{
    internal record Reply(string Password, string Host, int Port);

    public static Task<Reply?> Ask(Window owner, string title, string prompt, string action,
        bool password = true, bool confirm = false, int remotePort = 0)
    {
        var body = new StackPanel { Margin = new Thickness(24), Spacing = 12 };
        var dialog = new Window
        {
            Title = title, Icon = owner.Icon, Content = body, Width = 480, SizeToContent = SizeToContent.Height,
            CanResize = false, WindowStartupLocation = WindowStartupLocation.CenterOwner,
            RequestedThemeVariant = ThemeVariant.Dark
        };
        body.Children.Add(new TextBlock { Text = title, FontSize = 21, FontWeight = FontWeight.SemiBold });
        body.Children.Add(new ScrollViewer { MaxHeight = 180,
            Content = new TextBlock { Text = prompt, TextWrapping = TextWrapping.Wrap } });
        var host = new TextBox { PlaceholderText = "Remote IPv4 address or host name" };
        var port = new TextBox { Text = remotePort.ToString(), MaxLength = 5 };
        if (remotePort != 0) { body.Children.Add(host); body.Children.Add(port); }
        var secret = new TextBox { PasswordChar = '●', PlaceholderText = "Password" };
        var repeat = new TextBox { PasswordChar = '●', PlaceholderText = "Repeat password" };
        if (password) body.Children.Add(secret);
        if (confirm) body.Children.Add(repeat);
        var error = new TextBlock { Foreground = Brushes.Salmon };
        body.Children.Add(error);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Spacing = 10 };
        var cancel = new Button { Content = "Cancel", IsCancel = true };
        var ok = new Button { Content = action, IsDefault = true };
        cancel.Click += (_, _) => dialog.Close();
        ok.Click += (_, _) =>
        {
            string value = secret.Text ?? "";
            if (password && (value.Length == 0 || System.Text.Encoding.UTF8.GetByteCount(value) > 4096))
                error.Text = "Enter a password of 1 to 4096 UTF-8 bytes.";
            else if (confirm && repeat.Text != value) error.Text = "The passwords do not match.";
            else if (remotePort != 0 && (string.IsNullOrWhiteSpace(host.Text) ||
                !int.TryParse(port.Text, out int parsed) || parsed is < 1 or > 65535))
                error.Text = "Enter a host and a valid port.";
            else dialog.Close(new Reply(value, host.Text?.Trim() ?? "", int.Parse(port.Text!)));
        };
        buttons.Children.Add(cancel);
        buttons.Children.Add(ok);
        body.Children.Add(buttons);
        dialog.Opened += (_, _) => (remotePort != 0 ? (Control)host : password ? secret : cancel).Focus();
        return dialog.ShowDialog<Reply?>(owner);
    }
}
