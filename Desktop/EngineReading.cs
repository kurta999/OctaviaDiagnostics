using System.Globalization;
using System.Text.RegularExpressions;

namespace OctaviaDiagnostics;

internal sealed record Signal(string Key, string Label, string Unit, string Format);

internal sealed record EngineSample(DateTimeOffset Time, IReadOnlyDictionary<string, double> Values)
{
    public static readonly Signal[] Signals =
    [
        new("rpm", "Engine speed", "rpm", "0"),
        new("coolant", "Coolant", "°C", "0.0"),
        new("fuel", "Injected fuel", "mg/stroke", "0.00"),
        new("duration", "Injection duration", "crank degrees", "0.00"),
        new("mafSpecified", "Air mass requested", "mg/stroke", "0.0"),
        new("mafActual", "Air mass actual", "mg/stroke", "0.0"),
        new("egrDuty", "EGR duty cycle", "%", "0.0"),
        new("boostSpecified", "Boost requested", "mbar abs.", "0"),
        new("boostActual", "Boost actual", "mbar abs.", "0"),
        new("boostDuty", "Boost control duty", "%", "0.0"),
        new("injector1", "Injector 1 correction", "mg/stroke", "0.00"),
        new("injector2", "Injector 2 correction", "mg/stroke", "0.00"),
        new("injector3", "Injector 3 correction", "mg/stroke", "0.00"),
        new("injector4", "Injector 4 correction", "mg/stroke", "0.00")
    ];

    public double? Get(string key) => Values.TryGetValue(key, out double value) ? value : null;
    public double? Rpm => Get("rpm");
    public double? Coolant => Get("coolant");
    public double? Fuel => Get("fuel");
    public double? Duration => Get("duration");
}

internal sealed record EngineFault(string Code, string RawStatus, string Protocol = "KWP", string Availability = "FF")
{
    public string Description => Code switch
    {
        "P1650" => "Powertrain CAN bus — missing message from the instrument cluster",
        "P0117" => "Engine coolant temperature sensor (G62) — signal too low",
        _ => "See the service information for this fault code"
    };

    public string StatusLabel
    {
        get
        {
            int raw = int.Parse(RawStatus, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
            int mask = int.Parse(Availability, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
            string state = Protocol == "UDS" ? InterpretUds(raw & mask, mask) : (raw & 0x60) switch
            {
                0x60 => "Present",
                0x40 => "Pending",
                0x20 => "Stored / inactive",
                _ => "State unavailable"
            };
            return $"{state} · 0x{RawStatus}";
        }
    }

    private static string InterpretUds(int status, int availability)
    {
        if ((status & 1) != 0)
            return "Present";
        if ((status & 4) != 0)
            return "Pending";
        if ((status & 8) != 0)
            return (availability & 1) != 0 ? "Confirmed / inactive" : "Confirmed";
        return (status & 0x22) != 0 ? "Previously failed" : "State unavailable";
    }
}

internal sealed partial record EngineReading(string? Vin, string? Software, string? Version, EngineSample? Sample,
    IReadOnlyList<EngineFault>? Faults)
{
    [GeneratedRegex(@"^Engine ECU software part (.+), version (.+)$", RegexOptions.CultureInvariant)]
    private static partial Regex EcuPattern();

    [GeneratedRegex(@"^Engine (?:ECU )?DTC (?:raw code ([0-9A-F]{4}) \([0-9]+\)|([PCBU][0-3][0-9A-F]{3})), raw status ([0-9A-F]{2})$",
        RegexOptions.CultureInvariant)]
    private static partial Regex FaultPattern();

    public static EngineReading Parse(IReadOnlyList<string> lines)
    {
        string? vin = null, software = null, version = null;
        var values = new Dictionary<string, double>(StringComparer.Ordinal);
        int? expectedCount = null;
        var faults = new List<EngineFault>();
        const string vinPrefix = "Engine ECU VIN ";
        const string faultsPrefix = "Engine ECU DTC records: ";

        foreach (var line in lines)
        {
            if (line.StartsWith(vinPrefix, StringComparison.Ordinal))
                vin = line[vinPrefix.Length..].Trim();
            if (line.StartsWith(faultsPrefix, StringComparison.Ordinal))
            {
                var countText = line.AsSpan(faultsPrefix.Length);
                int separator = countText.IndexOf(' ');
                if (separator >= 0)
                    countText = countText[..separator];
                if (int.TryParse(countText, NumberStyles.None, CultureInfo.InvariantCulture, out int faultCount))
                    expectedCount = faultCount;
            }

            var ecu = EcuPattern().Match(line);
            if (ecu.Success)
            {
                software = ecu.Groups[1].Value.Trim();
                version = ecu.Groups[2].Value.Trim();
            }

            var fault = FaultPattern().Match(line);
            if (fault.Success)
            {
                string code = fault.Groups[2].Success ? fault.Groups[2].Value : "0x" + fault.Groups[1].Value;
                faults.Add(new EngineFault(code, fault.Groups[3].Value));
            }

            ReadValue(values, line, "rpm", "Engine speed ");
            ReadValue(values, line, "coolant", "Coolant ");
            ReadValue(values, line, "fuel", "Injected quantity ");
            ReadValue(values, line, "duration", "Specified injection duration ");
            if (line.StartsWith("Metric ", StringComparison.Ordinal))
            {
                int separator = line.IndexOf(' ', 7);
                if (separator > 7)
                {
                    string key = line[7..separator];
                    if (EngineSample.Signals.Any(signal => signal.Key == key))
                        ReadValue(values, line, key, line[..(separator + 1)]);
                }
            }
        }

        EngineSample? sample = values.Count == 0 ? null : new(DateTimeOffset.Now, values);
        return new(vin, software, version, sample, expectedCount == faults.Count ? faults : null);
    }

    private static void ReadValue(Dictionary<string, double> values, string line, string key, string prefix)
    {
        if (!line.StartsWith(prefix, StringComparison.Ordinal))
            return;
        var number = line.AsSpan(prefix.Length);
        int separator = number.IndexOf(' ');
        if (separator > 0)
            number = number[..separator];
        if (double.TryParse(number, NumberStyles.AllowDecimalPoint | NumberStyles.AllowLeadingSign,
                CultureInfo.InvariantCulture, out double value) && double.IsFinite(value))
            values[key] = value;
    }
}
