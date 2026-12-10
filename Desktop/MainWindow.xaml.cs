using System.Globalization;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;

namespace OctaviaDiagnostics;

public partial class MainWindow : Window
{
    private readonly CancellationTokenSource lifetime = new();
    private readonly DispatcherTimer liveTimer = new() { Interval = TimeSpan.FromSeconds(5) };
    private readonly DispatcherTimer reconnectTimer = new() { Interval = TimeSpan.FromSeconds(2) };
    private readonly HashSet<string> supportedCommands = new(StringComparer.Ordinal);
    private readonly List<EngineSample> samples = [];
    private readonly Queue<string> logEntries = new();
    private SerialConnection? connection;
    private bool ready;
    private bool busy;
    private bool closing;
    private bool liveSupported;
    private bool reconnectRequested, resumeLive;
    private string? lastPort;
    private string? boardInfo;
    private string? vin;
    private string? software;
    private string? version;
    private IReadOnlyList<EngineFault>? faults;

    public MainWindow()
    {
        InitializeComponent();
        liveTimer.Tick += LiveTimer_Tick;
        reconnectTimer.Tick += ReconnectTimer_Tick;
        var preferences = DesktopPreferences.Load();
        lastPort = preferences.Port;
        ReconnectCheck.IsChecked = preferences.AutoReconnect;
        reconnectRequested = preferences.AutoReconnect && lastPort is not null;
        InitializeFeatures();
        ready = true;
        PopulatePorts();
        UpdateControls();
        reconnectTimer.Start();
    }

    private void Navigate(object sender, RoutedEventArgs e)
    {
        if (!ready || sender is not RadioButton nav)
            return;

        EnginePanel.Visibility = nav == EngineNav ? Visibility.Visible : Visibility.Collapsed;
        ObdPanel.Visibility = nav == ObdNav ? Visibility.Visible : Visibility.Collapsed;
        CanPanel.Visibility = nav == CanNav ? Visibility.Visible : Visibility.Collapsed;
        LogPanel.Visibility = nav == LogNav ? Visibility.Visible : Visibility.Collapsed;
        ModulesPanel.Visibility = nav == ModulesNav ? Visibility.Visible : Visibility.Collapsed;
        RecordingsPanel.Visibility = nav == RecordingsNav ? Visibility.Visible : Visibility.Collapsed;
        PageTitle.Text = nav.Tag as string;
        PageSubtitle.Text = nav == EngineNav ? "Škoda Octavia II · 1.9 TDI BXE" :
            nav == ObdNav ? "Emissions diagnostics over 500 kbit/s CAN" :
            nav == CanNav ? "Verify the Nucleo and its CAN connection" :
            nav == ModulesNav ? "Fault memory and identification across the vehicle" :
            nav == RecordingsNav ? "CSV capture, playback and side-by-side session comparison" :
            "Commands and replies from the current session";
    }

    private void PopulatePorts()
    {
        string? selected = PortPicker.SelectedItem as string;
        try
        {
            string[] ports = SerialConnection.GetPorts();
            PortPicker.ItemsSource = ports;
            PortPicker.SelectedItem = ports.FirstOrDefault(port => port == selected) ??
                                      ports.FirstOrDefault(port => port == lastPort) ??
                                      ports.FirstOrDefault(port => port == "COM9") ??
                                      ports.LastOrDefault();
            if (ports.Length == 0)
                SetStatus("No serial ports detected. Connect the ST-LINK USB cable, then refresh.", true);
        }
        catch (UnauthorizedAccessException error)
        {
            SetStatus(error.Message, true);
        }
    }

    private void PortPicker_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (ready)
            UpdateControls();
    }

    private void RefreshPorts_Click(object sender, RoutedEventArgs e) => PopulatePorts();

    private async void ConnectionButton_Click(object sender, RoutedEventArgs e)
    {
        if (connection is not null)
        {
            reconnectRequested = false;
            resumeLive = false;
            if (recordingWriter is not null)
                StopRecording();
            Disconnect();
            SetStatus("Disconnected. The last readings remain available in the session.");
            return;
        }
        if (PortPicker.SelectedItem is not string port || busy)
            return;
        reconnectRequested = ReconnectCheck.IsChecked == true;
        await Connect(port, reconnecting: false);
    }

    private async Task Connect(string port, bool reconnecting)
    {
        busy = true;
        SetStatus(reconnecting ? $"Reconnecting to {port}…" : $"Connecting to {port}…");
        UpdateControls();
        var cancellation = lifetime.Token;
        try
        {
            var result = await Task.Run(() =>
            {
                var serial = SerialConnection.Open(port);
                try
                {
                    CommandResult info = serial.Execute("info", cancellation);
                    if (!info.Lines.Any(line => line.StartsWith("OctaviaOBD ", StringComparison.Ordinal)))
                        throw new IOException("The COM port did not identify itself as OctaviaOBD.");
                    return (Serial: serial, Info: info, Help: serial.Execute("help", cancellation));
                }
                catch
                {
                    serial.Dispose();
                    throw;
                }
            }, cancellation);
            if (closing)
            {
                result.Serial.Dispose();
                return;
            }

            if (!reconnecting || boardInfo is null)
                ResetSession();
            connection = result.Serial;
            boardInfo = result.Info.Lines.First(line => line.StartsWith("OctaviaOBD ", StringComparison.Ordinal));
            supportedCommands.Clear();
            foreach (string command in result.Help.Lines.SelectMany(line => line.Split(' ', StringSplitOptions.RemoveEmptyEntries)))
                supportedCommands.Add(command);
            liveSupported = supportedCommands.Contains("vaglive");
            CanOutput.Text = boardInfo;
            lastPort = port;
            reconnectRequested = ReconnectCheck.IsChecked == true;
            AppendLog(port + (reconnecting ? " reconnected" : " connected"), result.Info.Output);
            SetStatus(reconnecting ? $"Reconnected to {port}." : $"Connected to {port}. Scan the engine to read the VIN and faults.");
            SavePreferences();
            if (resumeLive && liveSupported)
                liveTimer.Start();
            resumeLive = false;
        }
        catch (Exception error) when (error is IOException or TimeoutException)
        {
            SetStatus(error.Message, true);
        }
        catch (OperationCanceledException) when (closing)
        {
        }
        finally
        {
            busy = false;
            if (!closing)
                UpdateControls();
        }
    }

    private void Disconnect()
    {
        liveTimer.Stop();
        connection?.Dispose();
        connection = null;
        liveSupported = false;
        supportedCommands.Clear();
        modulesReadSinceConnect.Clear();
        UpdateControls();
    }

    private void ReconnectCheck_Changed(object sender, RoutedEventArgs e)
    {
        if (!ready)
            return;
        reconnectRequested = ReconnectCheck.IsChecked == true && lastPort is not null;
        if (!reconnectRequested && connection is null)
            StopRecording();
        SavePreferences();
    }

    private void SavePreferences()
    {
        try
        {
            new DesktopPreferences(lastPort, ReconnectCheck.IsChecked == true).Save();
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            AppendLog("Settings", "Could not save the port preference. " + error.Message);
        }
    }

    private async void ReconnectTimer_Tick(object? sender, EventArgs e)
    {
        if (busy || closing)
            return;
        if (connection is { } serial)
        {
            bool present = true;
            try
            {
                if (lastPort is string activePort)
                    present = SerialConnection.GetPorts().Contains(activePort, StringComparer.OrdinalIgnoreCase);
            }
            catch (UnauthorizedAccessException)
            {
                // The driver can still report availability if registry enumeration fails.
            }
            if (!present || !serial.IsAvailable())
                HandleConnectionLoss("The Nucleo USB connection was lost.");
            return;
        }
        if (!reconnectRequested || lastPort is not string port)
            return;
        try
        {
            string[] ports = SerialConnection.GetPorts();
            if (ports.Contains(port, StringComparer.OrdinalIgnoreCase))
            {
                PortPicker.ItemsSource = ports;
                PortPicker.SelectedItem = port;
                await Connect(port, reconnecting: true);
            }
        }
        catch (UnauthorizedAccessException error)
        {
            SetStatus(error.Message, true);
        }
    }

    private void HandleConnectionLoss(string reason)
    {
        resumeLive = liveTimer.IsEnabled || recordingWriter is not null;
        if (!reconnectRequested)
            StopRecording();
        else if (recordingWriter is not null)
            RecordingStatus.Text = $"Recording paused while waiting for {lastPort} · {recordedSamples} samples";
        Disconnect();
        SetStatus(reconnectRequested ? $"{reason} Waiting for {lastPort}." : reason, true);
    }

    private async void RunCommand_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button { Tag: string command })
            await RunCommand(command);
    }

    private async void LiveButton_Click(object sender, RoutedEventArgs e)
    {
        if (liveTimer.IsEnabled)
        {
            liveTimer.Stop();
            if (recordingWriter is not null)
                RecordingStatus.Text = $"Recording paused with live refresh · {recordedSamples} samples";
            SetStatus("Live refresh paused.");
            UpdateControls();
        }
        else if (connection is not null && liveSupported && !busy)
        {
            liveTimer.Start();
            await RunCommand("vaglive");
        }
    }

    private async void LiveTimer_Tick(object? sender, EventArgs e)
    {
        if (!busy && connection is not null)
            await RunCommand("vaglive");
    }

    private async Task RunCommand(string command)
    {
        if (connection is not { } serial || busy)
            return;
        if (command == "vaglive" && !liveSupported)
            command = "vag"; // A manual snapshot also works with the earlier firmware.

        busy = true;
        SetStatus(command switch
        {
            "vag" => "Reading the engine ECU and fault memory…",
            "vaglive" => "Reading the engine measuring block…",
            "vagmodules" => "Scanning the vehicle modules…",
            _ when command.StartsWith("vag", StringComparison.Ordinal) => "Reading the module fault details…",
            "listen" => "Listening for CAN traffic…",
            _ => "Waiting for the Nucleo…"
        });
        UpdateControls();
        var cancellation = lifetime.Token;
        try
        {
            var result = await Task.Run(() => serial.Execute(command, cancellation), cancellation);
            if (closing)
                return;
            AppendLog(command, result.Output);
            if (command is "vag" or "vaglive")
            {
                var reading = EngineReading.Parse(result.Lines);
                UpdateEngine(command, reading);
            }
            else if (command.StartsWith("vag", StringComparison.Ordinal))
            {
                UpdateModuleResults(result);
                SetStatus(result.Succeeded ? "Module request complete." : "The module did not return usable diagnostic data.",
                          !result.Succeeded);
            }
            else if (command is "info" or "listen" or "selftest")
            {
                CanOutput.Text = result.Output;
                SetStatus(command == "selftest" && !result.Succeeded
                    ? "The internal CAN loopback failed." : "CAN check complete.", command == "selftest" && !result.Succeeded);
            }
            else
            {
                ObdOutput.Text = result.Output;
                SetStatus(result.Succeeded ? "OBD-II command completed." : "The OBD-II command returned no usable ECU data.",
                          !result.Succeeded);
            }
        }
        catch (Exception error) when (error is IOException or TimeoutException)
        {
            AppendLog(command, error.Message);
            HandleConnectionLoss(error.Message);
        }
        catch (OperationCanceledException) when (closing)
        {
        }
        finally
        {
            busy = false;
            if (!closing)
                UpdateControls();
        }
    }

    private void UpdateEngine(string command, EngineReading reading)
    {
        vin = reading.Vin ?? vin;
        software = reading.Software ?? software;
        version = reading.Version ?? version;
        UpdateVinDisplay();
        SoftwareValue.Text = software is null ? "—" : $"{software} · {version}";

        if (command == "vag")
            ShowEngineFaults(reading.Faults);

        if (reading.Sample is { } sample)
        {
            if (samples.Count == 120)
                samples.RemoveAt(0);
            samples.Add(sample);
            RpmValue.Text = FormatValue(sample.Rpm, "0");
            CoolantValue.Text = FormatValue(sample.Coolant, "0.0");
            FuelValue.Text = FormatValue(sample.Fuel, "0.00");
            DurationValue.Text = FormatValue(sample.Duration, "0.00");
            SampleTime.Text = $"Sample {sample.Time:HH:mm:ss}";
            UpdateChart();
            UpdateAdvanced(sample);
            RecordSample(sample);
        }

        bool received = reading.Sample is not null || reading.Vin is not null ||
                        reading.Software is not null || reading.Faults is not null;
        if ((command == "vaglive" || liveTimer.IsEnabled) && reading.Sample is null)
        {
            liveTimer.Stop();
            SetStatus("The ECU returned no live sample. Live refresh is paused.", true);
        }
        else if (liveTimer.IsEnabled)
            SetStatus("Live refresh is running every five seconds.");
        else if (received)
            SetStatus(command == "vag" && reading.Faults is null
                ? "The ECU replied. Fault memory was unavailable."
                : command == "vag" ? "Engine scan complete." : "Live sample received.", command == "vag" && reading.Faults is null);
        else
            SetStatus("The engine ECU returned no usable data. See the session log for the reply.", true);
    }

    private void HideVin_Changed(object sender, RoutedEventArgs e) => UpdateVinDisplay();

    private void UpdateVinDisplay() =>
        VinValue.Text = vin is null ? "—" : HideVinCheck.IsChecked == true ? "Hidden" : vin;

    private void ShowEngineFaults(IReadOnlyList<EngineFault>? currentFaults)
    {
        faults = currentFaults;
        FaultRows.ItemsSource = faults;
        FaultSummary.Text = faults?.Count switch
        {
            null => "The latest scan returned no fault-memory result.",
            0 => "The engine ECU reports zero stored codes.",
            1 => "1 fault record returned by the engine ECU.",
            int count => $"{count} fault records returned by the engine ECU."
        };
    }

    private static string FormatValue(double? value, string format) =>
        value?.ToString(format, CultureInfo.CurrentCulture) ?? "—";

    private void ChartMetric_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (ready)
            UpdateChart();
    }

    private void UpdateChart() => TrendChart.UpdateLive(samples, SelectedSignal(ChartMetric));

    private void ResetSession()
    {
        liveTimer.Stop();
        samples.Clear();
        logEntries.Clear();
        LogOutput.Clear();
        vin = software = version = null;
        faults = null;
        VinValue.Text = SoftwareValue.Text = "—";
        RpmValue.Text = CoolantValue.Text = FuelValue.Text = DurationValue.Text = "—";
        SampleTime.Text = "No sample yet";
        FaultSummary.Text = "Scan the engine to read the stored codes.";
        FaultRows.ItemsSource = null;
        moduleReadings.Clear();
        ModuleRows.ItemsSource = ModuleTarget.All.Select(target => new ModuleReading(target)).ToArray();
        ModuleRows.SelectedIndex = 0;
        UpdateAdvanced(null);
        ObdOutput.Text = "Choose an OBD-II command to see the ECU replies.";
        UpdateChart();
    }

    private void AppendLog(string caption, string output)
    {
        while (logEntries.Count >= 200)
            logEntries.Dequeue();
        logEntries.Enqueue($"[{DateTimeOffset.Now:HH:mm:ss}] {caption}{Environment.NewLine}{output}");
        LogOutput.Text = SessionLog();
        LogOutput.ScrollToEnd();
    }

    private string SessionLog() => string.Join(Environment.NewLine + Environment.NewLine, logEntries);

    private void SetStatus(string text, bool warning = false)
    {
        StatusText.Text = text;
        StatusText.Foreground = (Brush)FindResource(warning ? "Warning" : "Muted");
    }

    private void UpdateControls()
    {
        bool connected = connection is not null;
        ConnectionButton.Content = connected ? "Disconnect" : "Connect";
        ConnectionButton.IsEnabled = !busy && (connected || PortPicker.SelectedItem is string);
        PortPicker.IsEnabled = RefreshPorts.IsEnabled = !connected && !busy;
        ConnectionState.Text = connected ? $"{PortPicker.SelectedItem} connected" : busy ? "Connecting" : "Disconnected";
        ConnectionDot.Fill = (Brush)FindResource(connected ? "Accent" : "Inactive");
        EngineScan.IsEnabled = ReadLive.IsEnabled = connected && !busy;
        LiveButton.Content = liveTimer.IsEnabled ? "Pause live" : "Start live";
        LiveButton.IsEnabled = connected && (liveTimer.IsEnabled || (liveSupported && !busy));
        LiveButton.ToolTip = connected && !liveSupported ? "Continuous refresh requires OctaviaOBD firmware 1.3 or later." : null;
        SetTaggedButtons(ObdPanel, connected && !busy);
        SetTaggedButtons(CanPanel, connected && !busy);
        ActivityBar.IsIndeterminate = busy;
        ActivityBar.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        EngineReport.IsEnabled = LogReport.IsEnabled = CopyLog.IsEnabled = logEntries.Count != 0;
        UpdateFeatureControls();
    }

    private static void SetTaggedButtons(Grid panel, bool enabled)
    {
        foreach (var toolbar in panel.Children.OfType<WrapPanel>())
        foreach (var button in toolbar.Children.OfType<Button>().Where(button => button.Tag is string))
            button.IsEnabled = enabled;
    }

    private void SaveReport_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new SaveFileDialog
        {
            Title = "Save diagnostics report",
            Filter = "Text report (*.txt)|*.txt",
            FileName = $"Octavia-{DateTime.Now:yyyy-MM-dd-HHmm}.txt"
        };
        if (dialog.ShowDialog(this) != true)
            return;

        var report = new StringBuilder("Octavia diagnostics").AppendLine().AppendLine()
            .AppendLine($"Exported {DateTimeOffset.Now:yyyy-MM-dd HH:mm:ss zzz}")
            .AppendLine(boardInfo ?? "Nucleo firmware unknown")
            .AppendLine($"VIN {vin ?? "Unread"}")
            .AppendLine($"Engine ECU software {software ?? "Unread"} {version}").AppendLine();
        if (samples.LastOrDefault() is { } sample)
        {
            report.AppendLine($"Live sample {sample.Time:HH:mm:ss}")
                .AppendLine($"Engine speed {FormatValue(sample.Rpm, "0")} rpm")
                .AppendLine($"Coolant {FormatValue(sample.Coolant, "0.0")} °C")
                .AppendLine($"Injected fuel {FormatValue(sample.Fuel, "0.00")} mg/stroke")
                .AppendLine($"Injection duration {FormatValue(sample.Duration, "0.00")} crank degrees").AppendLine();
            foreach (var signal in EngineSample.Signals.Skip(4))
                if (sample.Get(signal.Key) is double value)
                    report.AppendLine($"{signal.Label} {FormatValue(value, signal.Format)} {signal.Unit}");
            report.AppendLine();
        }
        report.AppendLine(FaultSummary.Text);
        if (faults is not null)
        {
            foreach (var fault in faults)
                report.AppendLine($"{fault.Code} | {fault.Description} | {fault.StatusLabel}");
        }
        foreach (var module in moduleReadings.Values)
        {
            report.AppendLine().AppendLine($"{module.Address} · {module.Name} · {module.Protocol} · {module.PartNumber}")
                .AppendLine(module.Status);
            foreach (var fault in module.Faults)
                report.AppendLine($"{fault.Code} | {fault.Description} | {fault.StatusLabel}");
            foreach (var snapshot in module.Snapshots)
                report.AppendLine($"Freeze frame {snapshot}");
        }
        report.AppendLine().AppendLine("Session log").AppendLine(SessionLog());

        try
        {
            File.WriteAllText(dialog.FileName, report.ToString(), Encoding.UTF8);
            SetStatus($"Saved {Path.GetFileName(dialog.FileName)}.");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            SetStatus($"Could not save report. {error.Message}", true);
        }
    }

    private void CopyLog_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            Clipboard.SetText(SessionLog());
            SetStatus("Session log copied.");
        }
        catch (System.Runtime.InteropServices.COMException)
        {
            SetStatus("The clipboard is busy. Try copying the log again.", true);
        }
    }

    private void OpenWiring_Click(object sender, RoutedEventArgs e)
    {
        var diagram = new Image
        {
            Source = new BitmapImage(new Uri("pack://application:,,,/Assets/wiring.png")),
            Stretch = Stretch.Uniform,
            Margin = new Thickness(12)
        };
        new Window
        {
            Owner = this, Title = "OBD-II CAN wiring", Width = 1040, Height = 680,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Background = (Brush)FindResource("Canvas"), Content = diagram
        }.ShowDialog();
    }

    protected override void OnClosed(EventArgs e)
    {
        closing = true;
        liveTimer.Stop();
        reconnectTimer.Stop();
        playbackTimer.Stop();
        StopRecording();
        lifetime.Cancel();
        connection?.Dispose();
        lifetime.Dispose();
        base.OnClosed(e);
    }
}
