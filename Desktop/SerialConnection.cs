using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;

namespace OctaviaDiagnostics;

internal sealed record CommandResult(string Command, IReadOnlyList<string> Lines)
{
    public bool Succeeded => Lines.Contains("OK 1", StringComparer.Ordinal);
    public string Output => string.Join(Environment.NewLine, Lines.Where(line => line is not ("OK 1" or "OK 0")));
}

internal sealed partial class SerialConnection : IDisposable
{
    private readonly SafeFileHandle handle;

    [GeneratedRegex(@"^COM([1-9][0-9]*)$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant)]
    private static partial Regex PortPattern();

    private SerialConnection(SafeFileHandle handle) => this.handle = handle;

    public static string[] GetPorts()
    {
        using var key = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DEVICEMAP\SERIALCOMM");
        return key?.GetValueNames()
            .Select(name => key.GetValue(name) as string)
            .OfType<string>()
            .Where(name => PortPattern().IsMatch(name))
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .OrderBy(name => int.Parse(name.AsSpan(3)))
            .ToArray() ?? [];
    }

    public static SerialConnection Open(string port)
    {
        if (!PortPattern().IsMatch(port))
            throw new ArgumentException("Select a Windows COM port.", nameof(port));

        const uint readWrite = 0xC0000000;
        const uint openExisting = 3;
        var handle = CreateFile(@"\\.\" + port.ToUpperInvariant(), readWrite, 0, IntPtr.Zero,
            openExisting, 0, IntPtr.Zero);
        try
        {
            Check(!handle.IsInvalid, $"Open {port}");
            var settings = new Dcb { Length = (uint)Marshal.SizeOf<Dcb>() };
            Check(GetCommState(handle, ref settings), "Read serial settings");
            settings.BaudRate = 115200;
            settings.Flags = 1U | (1U << 4); // Binary transfer and enabled DTR. No flow control.
            settings.ByteSize = 8;
            settings.Parity = 0;
            settings.StopBits = 0;
            settings.XonChar = 17;
            settings.XoffChar = 19;
            Check(SetCommState(handle, ref settings), "Set 115200 baud, 8N1");
            var timeouts = new CommTimeouts
            {
                ReadInterval = uint.MaxValue,
                ReadMultiplier = uint.MaxValue,
                ReadConstant = 125,
                WriteConstant = 1000
            };
            Check(SetCommTimeouts(handle, ref timeouts), "Set serial timeouts");
            Check(PurgeComm(handle, 0x0008), "Clear serial input");
            return new SerialConnection(handle);
        }
        catch
        {
            handle.Dispose();
            throw;
        }
    }

    public CommandResult Execute(string command, CancellationToken cancellationToken)
    {
        // The firmware console accepts a complete lower-case command terminated by LF.
        if (command is not ("info" or "help" or "vag" or "vaglive" or "scan" or "probe" or "dtc" or
                            "vin" or "live" or "selftest" or "listen" or "vagmodules") &&
            !ModuleTarget.All.Any(module => module.Command == command ||
                module.ClearCommand("KWP") == command || module.ClearCommand("UDS") == command))
            throw new ArgumentException("Unknown diagnostics command.", nameof(command));

        cancellationToken.ThrowIfCancellationRequested();
        var request = Encoding.ASCII.GetBytes(command + "\n");
        Check(WriteFile(handle, request, (uint)request.Length, out var written, IntPtr.Zero),
            "Send diagnostic command");
        if (written != request.Length)
            throw new IOException("Windows accepted only part of the diagnostic command.");

        var timeout = command switch
        {
            "info" or "help" => TimeSpan.FromSeconds(4),
            "listen" => TimeSpan.FromSeconds(5),
            "vagmodules" => TimeSpan.FromSeconds(65),
            _ => TimeSpan.FromSeconds(40)
        };
        var timer = Stopwatch.StartNew();
        var response = new List<string>();
        var line = new StringBuilder(160);
        var buffer = new byte[512];
        int received = 0;
        while (timer.Elapsed < timeout)
        {
            cancellationToken.ThrowIfCancellationRequested();
            Check(ReadFile(handle, buffer, (uint)buffer.Length, out var count, IntPtr.Zero), "Read diagnostic reply");
            received += (int)count;
            if (received > 131_072)
                throw new IOException("The serial reply exceeded the expected size.");

            for (int index = 0; index < count; index++)
            {
                char character = (char)buffer[index];
                if (character >= ' ' && character <= '~')
                    line.Append(character);
                if (character != '\n')
                    continue;

                string text = line.ToString();
                line.Clear();
                if (text == "END " + command)
                    return new CommandResult(command, response);
                if (text.Length != 0 && text != "END boot")
                    response.Add(text);
            }
        }
        throw new TimeoutException($"The Nucleo did not finish '{command}'. Check the selected COM port and firmware.");
    }

    public void Dispose() => handle.Dispose();

    public bool IsAvailable()
    {
        var settings = new Dcb { Length = (uint)Marshal.SizeOf<Dcb>() };
        return !handle.IsClosed && GetCommState(handle, ref settings);
    }

    private static void Check(bool success, string operation)
    {
        if (success)
            return;

        int code = Marshal.GetLastWin32Error();
        string reason = code is 5 or 32
            ? "Access denied. Close any terminal or diagnostic script using that COM port."
            : new Win32Exception(code).Message;
        throw new IOException($"{operation}. {reason}");
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Dcb
    {
        public uint Length, BaudRate, Flags;
        public ushort Reserved, XonLimit, XoffLimit;
        public byte ByteSize, Parity, StopBits, XonChar, XoffChar, ErrorChar, EofChar, EventChar;
        public ushort Reserved1;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct CommTimeouts
    {
        public uint ReadInterval, ReadMultiplier, ReadConstant, WriteMultiplier, WriteConstant;
    }

    [DllImport("kernel32.dll", EntryPoint = "CreateFileW", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr security,
        uint disposition, uint flags, IntPtr template);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetCommState(SafeFileHandle file, ref Dcb settings);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetCommState(SafeFileHandle file, ref Dcb settings);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetCommTimeouts(SafeFileHandle file, ref CommTimeouts timeouts);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool PurgeComm(SafeFileHandle file, uint flags);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool ReadFile(SafeFileHandle file, [Out] byte[] bytes, uint count, out uint read, IntPtr overlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool WriteFile(SafeFileHandle file, byte[] bytes, uint count, out uint written, IntPtr overlapped);
}
