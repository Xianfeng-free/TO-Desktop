using Microsoft.UI;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;
using Windows.UI;

namespace TO.Settings;

internal static partial class WidgetFaces
{
    // Gallery sample only. Match the desktop face in DIP without touching the user's journal.
    private static void Water(Canvas c, string size, DateTime now, Pal p)
    {
        int[] cups = [4, 7, 5, 8, 6, 3, 5];
        const int Goal = 8;
        bool large = size == "large";
        double cx = size == "small" ? 80 : large ? 87 : 70;
        double cy = large ? 83 : 55, radius = large ? 63 : 40;
        static Color Rgb(uint rgb) => Color.FromArgb(255, (byte)(rgb >> 16), (byte)(rgb >> 8), (byte)rgb);
        static string Count(int n) => $"{n} {Loc.T("Cups")}";

        void Wave(double level, double phase, double amplitude, Color ink)
        {
            const int Segments = 48;
            var points = new Point[2 * (Segments + 1)];
            for (int i = 0; i <= Segments; ++i)
            {
                double angle = Math.PI * i / Segments, x = -Math.Cos(angle), edge = Math.Max(0, Math.Sin(angle));
                double y = 1 - 2 * level + amplitude * Math.Sin(4.3 * x + phase);
                points[i] = new(cx + radius * x, cy + radius * Math.Clamp(y, -edge, edge));
                points[points.Length - i - 1] = new(cx + radius * x, cy + radius * edge);
            }
            var shape = new Polygon { Fill = new SolidColorBrush(ink) };
            foreach (var point in points) shape.Points.Add(point);
            c.Children.Add(shape);
        }

        void Gradient(double x, double y, double width, double height, Color a, Color b, bool vertical)
        {
            var brush = new LinearGradientBrush { StartPoint = new(0, 0), EndPoint = vertical ? new(0, 1) : new(1, 0) };
            brush.GradientStops.Add(new GradientStop { Color = a, Offset = 0 });
            brush.GradientStops.Add(new GradientStop { Color = b, Offset = 1 });
            var rect = new Rectangle
            {
                Width = width,
                Height = height,
                RadiusX = Math.Min(width, height) / 2,
                RadiusY = Math.Min(width, height) / 2,
                Fill = brush,
            };
            Canvas.SetLeft(rect, x);
            Canvas.SetTop(rect, y);
            c.Children.Add(rect);
        }

        double fill = (double)cups[^1] / Goal, level = fill * 0.91;
        Circle(c, cx, cy, radius + 4, A(Rgb(0x036CF0), 0.16));
        Circle(c, cx, cy, radius, A(Rgb(0x103D74), 0.94));
        Wave(level + 0.035, -8, 0.074, Rgb(0x5DE6FF));
        Wave(level, 10.6, 0.078, Rgb(0x079BEE));
        Wave(level * 0.8, -6.6, 0.068, A(Rgb(0x0961E2), 0.83));
        Arc(c, cx, cy, radius - 4, 207, 42, A(Colors.White, 0.46), 2.4, true);
        Arc(c, cx, cy, radius - 3, 24, 35, A(Colors.White, 0.48), 1.5, true);
        Arc(c, cx, cy, radius + 1, -90, 360, A(Colors.White, 0.52), 1.4, false);
        Arc(c, cx, cy, radius + 1, -90, 360 * fill, Rgb(0x5DE6FF), 2.8, true);
        for (int i = 0; i < 5; ++i)
        {
            double dx = (i % 2 == 1 ? -1 : 1) * (0.55 + 0.085 * (i % 3));
            Circle(c, cx + radius * dx, cy + radius * (0.2 - 0.2 * i), radius * (i % 2 == 1 ? 0.028 : 0.041), A(Colors.White, 0.38));
        }
        Text(c, $"{cups[^1]}", cx - radius, cy - 0.75 * radius, cx + radius, cy + 0.39 * radius, 0.85 * radius, Colors.White, 2, 1, p);
        Text(c, large ? Loc.T("Cups") : "/ " + Count(Goal), cx - radius, cy + 0.22 * radius, cx + radius, cy + 0.69 * radius,
             large ? 15 : 11, Colors.White, 2, 1, p);

        if (large)
        {
            Text(c, Loc.T("Water today"), 177, 23, 321, 55, 20, p.Text, 2, 0, p);
            Text(c, Loc.T("Goal") + "  " + Count(Goal), 177, 55, 321, 80, 14, p.Sub, 2, 0, p);
            Line(c, 23, 156, 313, 156, p.Track, 1);
        }
        double minus = large ? 197 : cx - 38, plus = minus + (large ? 77 : 61);
        double mid = large ? 113 : 124, r = large ? 21 : 18, button = large ? 45 : 34;
        Circle(c, minus, mid, r, p.Track);
        Arc(c, minus, mid, r, 0, 360, A(p.Text, 0.2), 1, false);
        Gradient(plus - button, mid - r, 2 * button, 2 * r, Rgb(0x049ADB), Rgb(0x0863EB), false);
        Line(c, minus - 6, mid, minus + 6, mid, p.Text, 2.4);
        Line(c, plus - 6, mid, plus + 6, mid, Colors.White, 2.4);
        Line(c, plus, mid - 6, plus, mid + 6, Colors.White, 2.4);
        if (size == "small") return;

        double left = large ? 21 : 139, step = large ? 42 : 26, right = left + 7 * step;
        double top = large ? 167 : 13, bottom = large ? 286 : 117, height = bottom - top - 47;
        Text(c, Loc.T("Last 7 days"), left, top, right - 82, top + 23, large ? 16 : 13, p.Text, 2, 0, p);
        Text(c, Count(cups.Sum()), right - 82, top, right, top + 23, large ? 16 : 13, p.Text, 2, 2, p);
        for (int i = 0; i < cups.Length; ++i)
        {
            double x = left + (i + 0.5) * step, half = large ? 10 : 6, bar = height * cups[i] / Goal;
            double opacity = i == 6 ? 1 : 0.66;
            bool full = cups[i] >= Goal;
            Fill(c, x - half, bottom - height, x + half, bottom, half, p.Track);
            Gradient(x - half, bottom - bar, 2 * half, bar, A(Rgb(full ? 0x41E4C1u : 0x47DFFFu), opacity),
                     A(Rgb(full ? 0x00A090u : 0x0876F9u), opacity), true);
            var ink = i == 6 ? p.Text : p.Sub;
            Text(c, $"{cups[i]}", x - step / 2, bottom - height - 19, x + step / 2, bottom - height, large ? 13 : 11, ink, 2, 1, p);
            Text(c, Loc.T(WeekShort[(Weekday(now) + 1 + i) % 7]), x - step / 2, bottom + 3, x + step / 2, bottom + 23,
                 large ? 12 : 10, ink, 2, 1, p);
            if (i == 6) Circle(c, x, bottom + 26, 2.2, Rgb(0x078CFF));
        }
    }
}
