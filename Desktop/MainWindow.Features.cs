using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using Microsoft.Win32;

namespace OctaviaDiagnostics;

public partial class MainWindow
{
    private readonly Dictionary<string, ModuleReading> moduleReadings = new();
    private readonly HashSet<string> modulesReadSinceConnect = new();
    private readonly DispatcherTimer playbackTimer = new() { Interval = TimeSpan.FromMilliseconds(125) };
    private readonly Stopwatch playbackClock = new();
    private EngineSample[] recordingA = [], recordingB = [];
    private string? recordingAName, recordingBName;
    private StreamWriter? recordingWriter;
    private string? recordingPath;
    private int recordedSamples;
    private bool loadingRecording;

    private void InitializeFeatures()
    {
        ModuleRows.ItemsSource = ModuleTarget.All.Select(target => new ModuleReading(target)).ToArray();
        ModuleRows.SelectedIndex = 0;
        UpdateModuleDetails();
        ChartMetric.ItemsSource = EngineSample.Signals;
        TrackOneSignal.ItemsSource = EngineSample.Signals;
        TrackTwoSignal.ItemsSource = EngineSample.Signals;
        ChartMetric.SelectedIndex = TrackOneSignal.SelectedIndex = 0;
        TrackTwoSignal.SelectedIndex = 1;
        playbackTimer.Tick += PlaybackTimer_Tick;
        UpdateAdvanced(null);
        UpdateRecordingDisplay();
        UpdateRecordingControls();
    }

    private void UpdateAdvanced(EngineSample? sample)
    {
        AdvancedValues.ItemsSource = EngineSample.Signals.Skip(4).Select(signal => new
        {
            signal.Label,
            Value = sample?.Get(signal.Key) is double value ? $"{FormatValue(value, signal.Format)} {signal.Unit}" : "—"
        }).ToArray();
    }

    private void ModuleRows_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (ready)
        {
            UpdateModuleDetails();
            UpdateFeatureControls();
        }
    }

    private void UpdateModuleDetails()
    {
        if (ModuleRows.SelectedItem is not ModuleReading module)
            return;

        ModuleTitle.Text = $"{module.Address} · {module.Name}";
        ModuleIdentity.Text = $"{module.Protocol} · {module.PartNumber}";
        var lines = new List<string> { module.Status };
        foreach (var fault in module.Faults)
        {
            lines.Add("");
            lines.Add($"{fault.Code}  ·  {fault.StatusLabel}");
            lines.Add(fault.Description);
        }
        if (module.Snapshots.Count > 0)
        {
            lines.Add("");
            lines.Add("Freeze-frame records");
            lines.AddRange(module.Snapshots);
        }
        if (module.Address is "42" or "62")
        {
            lines.Add("");
            lines.Add("Window movement requires a verified output test for this door controller.");
        }
        ModuleOutput.Text = string.Join(Environment.NewLine, lines);
    }

    private void UpdateModuleResults(CommandResult result)
    {
        if (result.Command == "vagmodules")
        {
            moduleReadings.Clear();
            modulesReadSinceConnect.Clear();
        }
        else if (ModuleTarget.All.FirstOrDefault(target => target.Command == result.Command) is { } requested)
        {
            moduleReadings.Remove(requested.Address);
            modulesReadSinceConnect.Remove(requested.Address);
        }
        foreach (ModuleReading module in ModuleReading.Parse(result.Lines))
        {
            moduleReadings[module.Address] = module;
            if (module.FaultMemoryRead)
                modulesReadSinceConnect.Add(module.Address);
        }

        string? selected = (ModuleRows.SelectedItem as ModuleReading)?.Address;
        ModuleRows.ItemsSource = ModuleTarget.All.Select(target =>
            moduleReadings.TryGetValue(target.Address, out var reading) ? reading : new ModuleReading(target)).ToArray();
        ModuleRows.SelectedItem = ModuleRows.Items.Cast<ModuleReading>().FirstOrDefault(module => module.Address == selected)
            ?? ModuleRows.Items[0];
        UpdateModuleDetails();
    }

    private async void ModuleDetails_Click(object sender, RoutedEventArgs e)
    {
        if (ModuleRows.SelectedItem is ModuleReading module)
            await RunCommand(module.Target.Command);
    }

    private async void ModuleClear_Click(object sender, RoutedEventArgs e)
    {
        if (connection is not { } serial || busy || ModuleRows.SelectedItem is not ModuleReading module ||
            ClearCommand(module) is not string command)
            return;

        busy = true;
        UpdateControls();
        bool confirmed = false;
        string? eraseStatus = null;
        try
        {
            var answer = MessageBox.Show(this,
                $"Erase all stored fault codes and their freeze-frame data from {module.Address} · {module.Name}?\n\n" +
                "The code list read before this operation remains in the session log.",
                "Clear module faults", MessageBoxButton.YesNo, MessageBoxImage.Warning, MessageBoxResult.No);
            if (answer != MessageBoxResult.Yes)
                return;

            confirmed = true;
            SetStatus($"Requesting fault-memory erase on {module.Name}…");
            var cancellation = lifetime.Token;
            var erase = await Task.Run(() => serial.Execute(command, cancellation), cancellation);
            if (closing)
                return;
            AppendLog(command, erase.Output);
            string prefix = $"ClearFault {module.Address} ";
            eraseStatus = erase.Lines.FirstOrDefault(line => line.StartsWith(prefix, StringComparison.Ordinal))?[prefix.Length..]
                ?? "Erase result unknown.";

            SetStatus("Reading fault memory again…");
            var result = await Task.Run(() => serial.Execute(module.Target.Command, cancellation), cancellation);
            if (closing)
                return;
            AppendLog(result.Command, result.Output);
            UpdateModuleResults(result);
            moduleReadings.TryGetValue(module.Address, out var updated);
            bool verified = updated is { FaultMemoryRead: true } && updated.Protocol == module.Protocol;
            if (module.Address == "01")
                ShowEngineFaults(verified ? updated!.Faults : null);
            string verification = !verified
                ? "The follow-up read could not verify fault memory."
                : updated!.Faults.Count == 0 ? "The follow-up read found zero faults."
                : $"The follow-up read found {updated.Faults.Count} fault record(s).";
            SetStatus($"{eraseStatus} {verification}", !erase.Succeeded || !verified || updated!.Faults.Count != 0);
        }
        catch (Exception error) when (error is IOException or TimeoutException)
        {
            if (confirmed)
            {
                string message = $"{eraseStatus ?? "Erase result unknown."} Read the module again before retrying.";
                AppendLog(command, message + " " + error.Message);
                HandleConnectionLoss(message);
            }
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

    private string? ClearCommand(ModuleReading module) =>
        modulesReadSinceConnect.Contains(module.Address) && module.Faults.Count != 0 &&
        module.Target.ClearCommand(module.Protocol) is string command && supportedCommands.Contains(command)
            ? command : null;

    private async void EngineDetails_Click(object sender, RoutedEventArgs e)
    {
        ModulesNav.IsChecked = true;
        ModuleRows.SelectedItem = ModuleRows.Items.Cast<ModuleReading>().First(module => module.Address == "01");
        await RunCommand("vagengine");
    }

    private void UpdateFeatureControls()
    {
        bool moduleAccess = connection is not null && supportedCommands.Contains("vagmodules") && !busy;
        ModuleScan.IsEnabled = EngineDetails.IsEnabled = moduleAccess;
        ModuleDetails.IsEnabled = moduleAccess && ModuleRows.SelectedItem is ModuleReading module &&
            supportedCommands.Contains(module.Target.Command);
        ModuleClear.IsEnabled = moduleAccess && ModuleRows.SelectedItem is ModuleReading selected &&
            ClearCommand(selected) is not null;
        UpdateRecordingControls();
    }

    private async void Record_Click(object sender, RoutedEventArgs e)
    {
        if (recordingWriter is not null)
        {
            StopRecording();
            return;
        }
        if (connection is null || !liveSupported || busy)
            return;

        var dialog = new SaveFileDialog
        {
            Title = "Record engine samples",
            Filter = "CSV recording (*.csv)|*.csv",
            FileName = $"Octavia-live-{DateTime.Now:yyyy-MM-dd-HHmmss}.csv"
        };
        if (dialog.ShowDialog(this) != true)
            return;
        try
        {
            recordingWriter = SampleCsv.OpenRecording(dialog.FileName);
            recordingPath = dialog.FileName;
            recordedSamples = 0;
            RecordingCounter();
            liveTimer.Start();
            UpdateControls();
            if (!busy)
                await RunCommand("vaglive");
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            RecordingStatus.Text = $"Could not start recording. {error.Message}";
            SetStatus(RecordingStatus.Text, true);
        }
    }

    private void RecordSample(EngineSample sample)
    {
        if (recordingWriter is not { } writer)
            return;
        try
        {
            SampleCsv.Write(writer, sample);
            recordedSamples++;
            RecordingCounter();
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            StopRecording($"Recording stopped. {error.Message}");
        }
    }

    private void RecordingCounter() =>
        RecordingStatus.Text = $"Recording {Path.GetFileName(recordingPath)} · {recordedSamples} samples";

    private void StopRecording(string? status = null)
    {
        if (recordingWriter is not { } writer)
            return;
        recordingWriter = null;
        try
        {
            writer.Dispose();
        }
        catch (IOException error)
        {
            status ??= $"Could not finish saving the recording. {error.Message}";
        }
        RecordingStatus.Text = status ?? $"Saved {Path.GetFileName(recordingPath)} · {recordedSamples} samples";
        if (!closing)
            SetStatus(RecordingStatus.Text, status is not null);
        UpdateRecordingControls();
    }

    private void UpdateRecordingControls()
    {
        string action = recordingWriter is not null ? "Stop recording" : "Record CSV";
        RecordEngine.Content = RecordButton.Content = action;
        RecordEngine.IsEnabled = RecordButton.IsEnabled = recordingWriter is not null ||
            (connection is not null && liveSupported && !busy);
        CompareRecording.IsEnabled = !loadingRecording && recordingA.Length > 0;
        OpenRecording.IsEnabled = !loadingRecording;
        ClearComparison.IsEnabled = !loadingRecording && recordingB.Length > 0;
        PlaybackPosition.IsEnabled = PlaybackButton.IsEnabled = PlaybackSpan() > 0;
        PlaybackButton.Content = playbackTimer.IsEnabled ? "Pause" : "Play";
    }

    private async void OpenRecording_Click(object sender, RoutedEventArgs e) => await OpenCsv(false);
    private async void CompareRecording_Click(object sender, RoutedEventArgs e) => await OpenCsv(true);

    private async Task OpenCsv(bool compare)
    {
        var dialog = new OpenFileDialog
        {
            Title = compare ? "Open comparison recording" : "Open an Octavia recording",
            Filter = "CSV recording (*.csv)|*.csv",
            CheckFileExists = true
        };
        if (dialog.ShowDialog(this) != true)
            return;

        playbackTimer.Stop();
        loadingRecording = true;
        UpdateRecordingControls();
        try
        {
            EngineSample[] samples = await Task.Run(() => SampleCsv.Read(dialog.FileName));
            if (closing)
                return;
            if (compare)
            {
                recordingB = samples;
                recordingBName = Path.GetFileName(dialog.FileName);
            }
            else
            {
                recordingA = samples;
                recordingAName = Path.GetFileName(dialog.FileName);
                recordingB = [];
                recordingBName = null;
            }
            UpdateRecordingDisplay();
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            SetStatus(error.Message, true);
        }
        finally
        {
            loadingRecording = false;
            if (!closing)
                UpdateRecordingControls();
        }
    }

    private void ClearComparison_Click(object sender, RoutedEventArgs e)
    {
        recordingB = [];
        recordingBName = null;
        UpdateRecordingDisplay();
    }

    private void UpdateRecordingDisplay()
    {
        LoadedSessions.Text = recordingAName is null ? "Open a CSV to play its timeline." :
            $"Green · {recordingAName} ({recordingA.Length} samples)" +
            (recordingBName is null ? "" : $"    Blue · {recordingBName} ({recordingB.Length} samples)");
        PlaybackPosition.Maximum = Math.Max(0, PlaybackSpan());
        PlaybackPosition.Value = 0;
        UpdateRecordingCharts();
        UpdateRecordingControls();
    }

    private void RecordingSignals_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (ready)
            UpdateRecordingCharts();
    }

    private void UpdateRecordingCharts()
    {
        double span = PlaybackSpan();
        TrackOneChart.UpdateRecording(recordingA, recordingB, SelectedSignal(TrackOneSignal), span);
        TrackTwoChart.UpdateRecording(recordingA, recordingB, SelectedSignal(TrackTwoSignal), span);
        UpdatePlaybackCursor();
    }

    private static Signal SelectedSignal(ComboBox selector) => selector.SelectedItem as Signal ?? EngineSample.Signals[0];

    private double PlaybackSpan() => Math.Max(SpanOf(recordingA), SpanOf(recordingB));

    private static double SpanOf(EngineSample[] samples) =>
        samples.Length > 1 ? (samples[^1].Time - samples[0].Time).TotalSeconds : 0;

    private void Playback_Click(object sender, RoutedEventArgs e)
    {
        if (playbackTimer.IsEnabled)
            playbackTimer.Stop();
        else if (PlaybackSpan() > 0)
        {
            if (PlaybackPosition.Value >= PlaybackPosition.Maximum)
                PlaybackPosition.Value = 0;
            playbackClock.Restart();
            playbackTimer.Start();
        }
        UpdateRecordingControls();
    }

    private void PlaybackTimer_Tick(object? sender, EventArgs e)
    {
        double multiplier = PlaybackSpeed.SelectedIndex switch { 1 => 5, 2 => 20, _ => 1 };
        double advance = playbackClock.Elapsed.TotalSeconds * multiplier;
        playbackClock.Restart();
        PlaybackPosition.Value = Math.Min(PlaybackPosition.Maximum, PlaybackPosition.Value + advance);
        if (PlaybackPosition.Value >= PlaybackPosition.Maximum)
        {
            playbackTimer.Stop();
            UpdateRecordingControls();
        }
    }

    private void PlaybackPosition_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (ready)
            UpdatePlaybackCursor();
    }

    private void UpdatePlaybackCursor()
    {
        double seconds = PlaybackPosition.Value;
        PlaybackTime.Text = $"{Elapsed(seconds)} / {Elapsed(PlaybackSpan())}";
        TrackOneChart.SetCursor(seconds);
        TrackTwoChart.SetCursor(seconds);
        TrackOneValue.Text = CursorValue(SelectedSignal(TrackOneSignal), seconds);
        TrackTwoValue.Text = CursorValue(SelectedSignal(TrackTwoSignal), seconds);
    }

    private static string Elapsed(double seconds)
    {
        var time = TimeSpan.FromSeconds(seconds);
        return $"{(long)time.TotalMinutes}:{time.Seconds:00}";
    }

    private string CursorValue(Signal signal, double seconds)
    {
        string Read(EngineSample[] source) => SampleAt(source, seconds)?.Get(signal.Key) is double value
            ? $"{FormatValue(value, signal.Format)} {signal.Unit}" : "—";
        return recordingB.Length == 0 ? Read(recordingA) : $"A  {Read(recordingA)}    B  {Read(recordingB)}";
    }

    private static EngineSample? SampleAt(EngineSample[] source, double seconds)
    {
        if (source.Length == 0 || seconds > SpanOf(source) + 0.0001)
            return null;
        DateTimeOffset target = source[0].Time.AddSeconds(seconds);
        int first = 0, last = source.Length;
        while (first + 1 < last)
        {
            int middle = first + (last - first) / 2;
            if (source[middle].Time <= target)
                first = middle;
            else
                last = middle;
        }
        return source[first];
    }
}
