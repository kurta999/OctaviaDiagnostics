namespace OctaviaDiagnostics;

internal sealed record ModuleTarget(string Address, string Name, string Command)
{
    public static readonly ModuleTarget[] All =
    [
        new("19", "CAN gateway", "vaggateway"),
        new("17", "Instrument cluster", "vagcluster"),
        new("01", "Engine ECU", "vagengine"),
        new("03", "Brake electronics (ABS)", "vagabs"),
        new("15", "Airbag controller", "vagairbag"),
        new("02", "Automatic transmission", "vagtransmission"),
        new("08", "Climate control", "vagclimate"),
        new("09", "Central electrics", "vagelectrics"),
        new("16", "Steering column", "vagcolumn"),
        new("44", "Steering assist", "vagsteering"),
        new("56", "Radio", "vagradio"),
        new("42", "Driver door", "vagdriverdoor"),
        new("62", "Rear left door", "vagrearleftdoor")
    ];

    public string? ClearCommand(string protocol) => protocol switch
    {
        "KWP" => "clearkwp" + Command[3..],
        "UDS" => "clearuds" + Command[3..],
        _ => null
    };
}

internal sealed class ModuleReading(ModuleTarget target)
{
    public ModuleTarget Target { get; } = target;
    public string Name => Target.Name;
    public string Address => Target.Address;
    public string Protocol { get; private set; } = "—";
    public string Status { get; private set; } = "Awaiting scan";
    public string PartNumber { get; private set; } = "—";
    public List<EngineFault> Faults { get; } = [];
    public List<string> Snapshots { get; } = [];
    public bool FaultMemoryRead => Protocol is "KWP" or "UDS" &&
        Status == $"{Faults.Count} fault records";

    public static IEnumerable<ModuleReading> Parse(IEnumerable<string> lines)
    {
        var modules = new Dictionary<string, ModuleReading>();
        foreach (string line in lines)
        {
            string[] fields = line.Split(' ', 4, StringSplitOptions.RemoveEmptyEntries);
            if (fields.Length < 3 || fields[0] is not ("Module" or "ModuleId" or "ModuleFault" or "Snapshot" or "SnapshotInfo"))
                continue;
            var target = ModuleTarget.All.FirstOrDefault(module => module.Address == fields[1]);
            if (target is null)
                continue;
            if (!modules.TryGetValue(target.Address, out var reading))
                modules.Add(target.Address, reading = new ModuleReading(target));

            switch (fields[0])
            {
                case "Module" when fields.Length == 4:
                    reading.Protocol = fields[2] == "NONE" ? "—" : fields[2];
                    reading.Status = fields[3];
                    break;
                case "ModuleId":
                    reading.PartNumber = string.Join(' ', fields.Skip(2));
                    break;
                case "ModuleFault" when fields.Length == 4:
                    string[] code = fields[3].Split(' ', StringSplitOptions.RemoveEmptyEntries);
                    if (code.Length == 3 && IsStatus(code[1]) && IsStatus(code[2]))
                        reading.Faults.Add(new EngineFault(code[0], code[1], fields[2], code[2]));
                    break;
                case "Snapshot" when fields.Length == 4:
                    reading.Snapshots.Add($"{fields[2]}  ·  {fields[3]}");
                    break;
                case "SnapshotInfo" when fields.Length == 4:
                    reading.Snapshots.Add($"{fields[2]}  ·  {fields[3]}");
                    break;
            }
        }
        return modules.Values;
    }

    private static bool IsStatus(string value) =>
        value.Length == 2 && value.All(Uri.IsHexDigit);
}
