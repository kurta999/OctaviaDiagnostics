using System.IO;
using System.Text.Json;

namespace OctaviaDiagnostics;

internal sealed record DesktopPreferences(string? Port, bool AutoReconnect)
{
    private static readonly string SettingsPath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "OctaviaDiagnostics", "settings.json");

    public static DesktopPreferences Load()
    {
        try
        {
            return JsonSerializer.Deserialize<DesktopPreferences>(File.ReadAllText(SettingsPath)) ?? new(null, true);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException)
        {
            return new(null, true);
        }
    }

    public void Save()
    {
        string folder = Path.GetDirectoryName(SettingsPath)!;
        Directory.CreateDirectory(folder);
        string temporary = Path.Combine(folder, $"{Guid.NewGuid():N}.tmp");
        try
        {
            File.WriteAllText(temporary, JsonSerializer.Serialize(this));
            File.Move(temporary, SettingsPath, overwrite: true);
        }
        finally
        {
            File.Delete(temporary);
        }
    }
}
