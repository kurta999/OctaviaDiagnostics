using System.Globalization;
using System.Windows;
using System.Windows.Media;

namespace OctaviaDiagnostics;

public sealed class LiveChart : FrameworkElement
{
    private static readonly Brush GridLine = MakeBrush(55, 71, 74);
    private static readonly Brush Label = MakeBrush(168, 185, 183);
    private static readonly Brush Accent = MakeBrush(183, 237, 160);
    private static readonly Pen GridPen = MakePen(GridLine, 1);
    private static readonly Pen TrendPen = MakePen(Accent, 2);
    private static readonly Pen ComparePen = MakePen(MakeBrush(132, 194, 245), 2);
    private static readonly Pen CursorPen = MakePen(Label, 1);
    private static readonly Typeface Typeface = new("Segoe UI");
    private Point[] primary = [];
    private Point[] comparison = [];
    private double span = 30;
    private double? cursorSeconds;
    private string startLabel = "0:00";
    private string endLabel = "0:30";

    internal void UpdateLive(IReadOnlyList<EngineSample> samples, Signal signal)
    {
        DateTimeOffset end = samples.Count == 0 ? DateTimeOffset.Now : samples[^1].Time;
        span = samples.Count > 0 ? Math.Max(30, (end - samples[0].Time).TotalSeconds) : 30;
        DateTimeOffset start = end.AddSeconds(-span);
        primary = SelectPoints(samples, start, signal.Key);
        comparison = [];
        cursorSeconds = null;
        startLabel = start.ToString("HH:mm:ss");
        endLabel = end.ToString("HH:mm:ss");
        InvalidateVisual();
    }

    internal void UpdateRecording(EngineSample[] samples, EngineSample[] other, Signal signal, double duration)
    {
        span = Math.Max(1, duration);
        primary = samples.Length == 0 ? [] : SelectPoints(samples, samples[0].Time, signal.Key);
        comparison = other.Length == 0 ? [] : SelectPoints(other, other[0].Time, signal.Key);
        startLabel = "0:00";
        endLabel = TimeSpan.FromSeconds(span).TotalHours >= 1
            ? TimeSpan.FromSeconds(span).ToString(@"h\:mm\:ss") : TimeSpan.FromSeconds(span).ToString(@"m\:ss");
        InvalidateVisual();
    }

    internal void SetCursor(double seconds)
    {
        cursorSeconds = seconds;
        InvalidateVisual();
    }

    private static Point[] SelectPoints(IReadOnlyList<EngineSample> samples, DateTimeOffset start, string key)
    {
        var points = new List<Point>();
        foreach (var sample in samples)
            if (sample.Get(key) is double value)
                points.Add(new Point((sample.Time - start).TotalSeconds, value));
        if (points.Count <= 1600)
            return points.ToArray();

        var reduced = new List<Point> { points[0] };
        int stride = (points.Count + 799) / 800;
        for (int first = 0; first < points.Count; first += stride)
        {
            int low = first, high = first;
            for (int index = first + 1; index < Math.Min(first + stride, points.Count); index++)
            {
                if (points[index].Y < points[low].Y)
                    low = index;
                if (points[index].Y > points[high].Y)
                    high = index;
            }
            reduced.Add(points[Math.Min(low, high)]);
            if (low != high)
                reduced.Add(points[Math.Max(low, high)]);
        }
        reduced.Add(points[^1]);
        return reduced.ToArray();
    }

    protected override void OnRender(DrawingContext dc)
    {
        base.OnRender(dc);
        const double left = 51;
        const double top = 11;
        double width = ActualWidth - left - 11;
        double height = ActualHeight - top - 27;
        if (width <= 0 || height <= 0)
            return;

        var values = primary.Concat(comparison).Select(point => point.Y).ToArray();
        if (values.Length == 0)
        {
            double middle = top + height / 2;
            dc.DrawLine(GridPen, new Point(left, middle + 16), new Point(left + width, middle + 16));
            DrawText(dc, "Waiting for samples for this signal", left, middle - 12);
            return;
        }

        double minimum = values.Min(), maximum = values.Max();
        double range = Math.Max(maximum - minimum, Math.Max(Math.Abs(maximum) * .10, .1));
        double scale = Math.Pow(10, Math.Floor(Math.Log10(range / 3)));
        double step = scale * Math.Ceiling(range / (scale * 3));
        double min = Math.Floor((minimum - .3 * step) / step) * step;
        double max = Math.Ceiling((maximum + .3 * step) / step) * step;
        Point Map(Point point) => new(left + width * Math.Clamp(point.X / span, 0, 1),
                                     top + height * (max - point.Y) / (max - min));
        for (double value = min; value <= max + step / 100; value += step)
        {
            double y = Map(new Point(0, value)).Y;
            dc.DrawLine(GridPen, new Point(left, y), new Point(left + width, y));
            DrawText(dc, value.ToString("0.##", CultureInfo.CurrentCulture), 1, y - 8);
        }

        DrawSeries(dc, comparison, ComparePen, Map);
        DrawSeries(dc, primary, TrendPen, Map);
        if (cursorSeconds is double seconds)
        {
            double x = Map(new Point(seconds, 0)).X;
            dc.DrawLine(CursorPen, new Point(x, top), new Point(x, top + height));
        }
        DrawText(dc, startLabel, left, top + height + 5);
        DrawText(dc, endLabel, left + width - 49, top + height + 5);
    }

    private static void DrawSeries(DrawingContext dc, Point[] points, Pen pen, Func<Point, Point> map)
    {
        if (points.Length == 0)
            return;
        var previous = map(points[0]);
        for (int index = 1; index < points.Length; index++)
        {
            Point current = map(points[index]);
            dc.DrawLine(pen, previous, current);
            previous = current;
        }
        dc.DrawEllipse(pen.Brush, null, previous, 3.5, 3.5);
    }

    private void DrawText(DrawingContext dc, string text, double x, double y) =>
        dc.DrawText(new FormattedText(text, CultureInfo.CurrentCulture, FlowDirection.LeftToRight,
            Typeface, 11, Label, VisualTreeHelper.GetDpi(this).PixelsPerDip), new Point(x, y));

    private static Brush MakeBrush(byte r, byte g, byte b)
    {
        var brush = new SolidColorBrush(Color.FromRgb(r, g, b));
        brush.Freeze();
        return brush;
    }

    private static Pen MakePen(Brush brush, double width)
    {
        var pen = new Pen(brush, width);
        pen.Freeze();
        return pen;
    }
}
