using System.Globalization;
using System.IO;
using System.Text;

namespace OctaviaDiagnostics;

internal static class SampleCsv
{
    private const int ImportLimit = 100_000;
    private static readonly CultureInfo Culture = CultureInfo.InvariantCulture;

    public static StreamWriter OpenRecording(string path)
    {
        var writer = new StreamWriter(path, append: false, new UTF8Encoding(false)) { AutoFlush = true };
        try
        {
            writer.WriteLine("timestamp," + string.Join(',', EngineSample.Signals.Select(signal => signal.Key)));
            return writer;
        }
        catch
        {
            writer.Dispose();
            throw;
        }
    }

    public static void Write(StreamWriter writer, EngineSample sample)
    {
        writer.Write(sample.Time.ToString("O", Culture));
        foreach (Signal signal in EngineSample.Signals)
        {
            writer.Write(',');
            if (sample.Get(signal.Key) is double value)
                writer.Write(value.ToString("R", Culture));
        }
        writer.WriteLine();
    }

    public static EngineSample[] Read(string path)
    {
        using var reader = File.OpenText(path);
        string[] columns = (reader.ReadLine() ?? "").Split(',');
        var keys = EngineSample.Signals.Select(signal => signal.Key).ToHashSet(StringComparer.Ordinal);
        if (columns.Length < 2 || columns[0] != "timestamp" ||
            columns.Skip(1).Distinct(StringComparer.Ordinal).Count() != columns.Length - 1 ||
            columns.Skip(1).Any(column => !keys.Contains(column)))
            throw new InvalidDataException("This file does not have an Octavia Diagnostics CSV header.");

        var rows = new List<EngineSample>();
        int lineNumber = 1;
        while (reader.ReadLine() is { } line)
        {
            lineNumber++;
            if (string.IsNullOrWhiteSpace(line))
                continue;
            if (rows.Count == ImportLimit)
                throw new InvalidDataException($"The recording exceeds {ImportLimit:N0} samples.");
            string[] cells = line.Split(',');
            if (cells.Length != columns.Length ||
                !DateTimeOffset.TryParseExact(cells[0], "O", Culture, DateTimeStyles.None, out var timestamp))
                throw new InvalidDataException($"Invalid CSV row at line {lineNumber}.");
            var values = new Dictionary<string, double>(StringComparer.Ordinal);
            for (int index = 1; index < cells.Length; index++)
            {
                if (cells[index].Length == 0)
                    continue;
                if (!double.TryParse(cells[index], NumberStyles.Float, Culture, out var value) ||
                    !double.IsFinite(value) || Math.Abs(value) > int.MaxValue)
                    throw new InvalidDataException($"Invalid value at line {lineNumber} in {columns[index]}.");
                values[columns[index]] = value;
            }
            if (values.Count != 0)
                rows.Add(new EngineSample(timestamp, values));
        }
        if (rows.Count == 0)
            throw new InvalidDataException("The recording contains no samples.");
        return rows.OrderBy(sample => sample.Time).ToArray();
    }
}
