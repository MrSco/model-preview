// Model Preview setup: a small branded window wrapped around the real (Inno Setup) installer.
// A vase prints layer by layer on the left; the choices and the Install button are on the right.
// Install runs the embedded installer quietly (Windows asks for permission once) and the vase
// keeps turning until it finishes.
//   double-click            the window
//   /S                      no window: runs the installer silently (no File Explorer restart)
//   --preview               the window, but Install only pretends (nothing is installed)
//   --snapshot file.png [idle|installing|done]
//                           draws one frame to a picture and exits (for checking the look)
// Built by tools/wrap-installer.ps1 with the .NET Framework compiler that ships with Windows.
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

[assembly: AssemblyTitle("Model Preview setup")]
[assembly: AssemblyCompany("MrSco")]
[assembly: AssemblyProduct("Model Preview")]
[assembly: AssemblyCopyright("© 2026 Chainreactor, MrSco. MIT licence.")]

static class Program
{
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();

    [STAThread]
    static int Main(string[] args)
    {
        string snapshot = null, state = "idle";
        bool silent = false, preview = false;
        for (int i = 0; i < args.Length; i++)
        {
            if (string.Equals(args[i], "/S", StringComparison.OrdinalIgnoreCase)) silent = true;
            if (args[i] == "--preview") preview = true;
            if (args[i] == "--snapshot" && i + 1 < args.Length)
            {
                snapshot = args[i + 1];
                if (i + 2 < args.Length) state = args[i + 2];
            }
        }
        if (silent)
        {
            string core = Extract();
            try { return Run(core, "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /MERGETASKS=\"!refresh\"", false); }
            finally { TryDelete(core); }
        }
        try { SetProcessDPIAware(); } catch { }
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        if (snapshot != null)
        {
            using (var f = new SetupForm(true)) f.Snapshot(snapshot, state);
            return 0;
        }
        Application.Run(new SetupForm(preview));
        return 0;
    }

    public static Stream Resource(string name)
    {
        return Assembly.GetExecutingAssembly().GetManifestResourceStream(name);
    }

    public static string Version()
    {
        var v = Assembly.GetExecutingAssembly().GetName().Version;
        return v.Major + "." + v.Minor + "." + v.Build;
    }

    public static string Extract()
    {
        string path = Path.Combine(Path.GetTempPath(), "ModelPreviewSetup-" + Guid.NewGuid().ToString("N") + ".exe");
        using (Stream s = Resource("setup.core"))
        using (FileStream o = File.Create(path)) s.CopyTo(o);
        return path;
    }

    // Runs the installer and waits. Through the shell, so Windows shows its permission prompt;
    // a "no" there comes back as 1223.
    public static int Run(string exe, string args, bool shell)
    {
        var psi = new ProcessStartInfo(exe, args) { UseShellExecute = shell };
        if (!shell) psi.CreateNoWindow = true;
        try
        {
            using (var p = Process.Start(psi))
            {
                p.WaitForExit();
                return p.ExitCode;
            }
        }
        catch (Win32Exception e) { return e.NativeErrorCode; }
    }

    public static void TryDelete(string path)
    {
        for (int i = 0; i < 10; i++)
        {
            try { File.Delete(path); return; } catch { Thread.Sleep(300); }
        }
    }
}

class SetupForm : Form
{
    static readonly Color Paper = Color.FromArgb(243, 239, 230);
    static readonly Color Panel = Color.FromArgb(234, 228, 215);
    static readonly Color Ink = Color.FromArgb(16, 16, 18);
    static readonly Color InkSoft = Color.FromArgb(92, 92, 96);
    static readonly Color Signal = Color.FromArgb(31, 138, 128);
    static readonly Color Error = Color.FromArgb(178, 60, 40);

    const float W = 760, H = 460;      // layout size; everything is drawn at this size, scaled for the display
    const float PrintSeconds = 4.2f;
    const int Layers = 64;

    enum Stage { Idle, Installing, Done, Failed }
    Stage stage = Stage.Idle;
    string failure = "";
    bool associate = false, refresh = true;
    readonly bool pretend;
    readonly DateTime start = DateTime.UtcNow;
    double fixedTime = -1;
    readonly float scale;
    readonly System.Windows.Forms.Timer tick = new System.Windows.Forms.Timer { Interval = 16 };
    Point dragFrom;
    PointF mouse;
    readonly Image icon;

    // Hit areas, in layout units.
    static readonly RectangleF CloseBox = new RectangleF(722, 12, 26, 26);
    static readonly RectangleF AssocRow = new RectangleF(392, 190, 340, 52);
    static readonly RectangleF RefreshRow = new RectangleF(392, 252, 340, 52);
    static readonly RectangleF MainButton = new RectangleF(392, 336, 148, 42);
    static readonly RectangleF SecondButton = new RectangleF(552, 336, 112, 42);

    public SetupForm(bool previewOnly)
    {
        pretend = previewOnly;
        Text = "Model Preview setup";
        using (var g = CreateGraphics()) scale = g.DpiX / 96f;
        ClientSize = new Size((int)(W * scale), (int)(H * scale));
        StartPosition = FormStartPosition.CenterScreen;
        FormBorderStyle = FormBorderStyle.None;
        BackColor = Paper;
        DoubleBuffered = true;
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.UserPaint, true);
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }
        icon = Image.FromStream(Program.Resource("icon.png"));

        MouseDown += (s, e) => dragFrom = e.Location;
        MouseMove += (s, e) =>
        {
            mouse = new PointF(e.X / scale, e.Y / scale);
            Cursor = Clickable(mouse) ? Cursors.Hand : Cursors.Default;
            if (e.Button == MouseButtons.Left && !Clickable(new PointF(dragFrom.X / scale, dragFrom.Y / scale)))
                Location = new Point(Location.X + e.X - dragFrom.X, Location.Y + e.Y - dragFrom.Y);
        };
        MouseClick += (s, e) => ClickAt(new PointF(e.X / scale, e.Y / scale));
        KeyPreview = true;
        KeyDown += (s, e) =>
        {
            if (e.KeyCode == Keys.Escape && stage != Stage.Installing) Close();
            if (e.KeyCode == Keys.Enter) ClickAt(Center(MainButton));
        };
        tick.Tick += (s, e) => Invalidate();
        Shown += (s, e) => tick.Start();
        FormClosing += (s, e) => { if (stage == Stage.Installing) e.Cancel = true; };
    }

    static PointF Center(RectangleF r) { return new PointF(r.X + r.Width / 2, r.Y + r.Height / 2); }

    bool Clickable(PointF p)
    {
        if (CloseBox.Contains(p) && stage != Stage.Installing) return true;
        if (stage == Stage.Idle || stage == Stage.Failed)
            return AssocRow.Contains(p) || RefreshRow.Contains(p) || MainButton.Contains(p);
        if (stage == Stage.Done) return MainButton.Contains(p) || SecondButton.Contains(p);
        return false;
    }

    void ClickAt(PointF p)
    {
        if (CloseBox.Contains(p) && stage != Stage.Installing) { Close(); return; }
        if (stage == Stage.Idle || stage == Stage.Failed)
        {
            if (AssocRow.Contains(p)) associate = !associate;
            else if (RefreshRow.Contains(p)) refresh = !refresh;
            else if (MainButton.Contains(p)) Begin();
        }
        else if (stage == Stage.Done)
        {
            if (MainButton.Contains(p)) { OpenViewer(); Close(); }
            else if (SecondButton.Contains(p)) Close();
        }
        Invalidate();
    }

    void OpenViewer()
    {
        try
        {
            string exe = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Model Preview", "ModelPreview.exe");
            if (File.Exists(exe)) Process.Start(exe);
        }
        catch { }
    }

    void Begin()
    {
        stage = Stage.Installing;
        string tasks = (associate ? "associate," : "") + (refresh ? "refresh" : "");
        var worker = new Thread(() =>
        {
            int code;
            if (pretend) { Thread.Sleep(5000); code = 0; }
            else
            {
                string core = null;
                try
                {
                    core = Program.Extract();
                    string log = Path.Combine(Path.GetTempPath(), "ModelPreview-setup.log");
                    code = Program.Run(core, "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /TASKS=\"" + tasks.TrimEnd(',') +
                                             "\" /LOG=\"" + log + "\"", true);
                }
                catch { code = -1; }
                finally { if (core != null) Program.TryDelete(core); }
            }
            BeginInvoke(new Action(() =>
            {
                if (code == 0) stage = Stage.Done;
                else
                {
                    stage = Stage.Failed;
                    failure = code == 1223
                        ? "Windows needs your permission to install. Click Install to try again."
                        : "Setup did not finish (code " + code + "). The log is ModelPreview-setup.log in your temp folder.";
                }
                Invalidate();
            }));
        });
        worker.IsBackground = true;
        worker.Start();
    }

    public void Snapshot(string file, string state)
    {
        stage = state == "installing" ? Stage.Installing : state == "done" ? Stage.Done : Stage.Idle;
        fixedTime = state == "idle" ? 2.6 : 7.0;
        using (var bmp = new Bitmap(ClientSize.Width, ClientSize.Height))
        {
            using (var g = Graphics.FromImage(bmp)) Draw(g);
            bmp.Save(file, System.Drawing.Imaging.ImageFormat.Png);
        }
    }

    protected override void OnPaint(PaintEventArgs e) { Draw(e.Graphics); }

    double Now() { return fixedTime >= 0 ? fixedTime : (DateTime.UtcNow - start).TotalSeconds; }

    void Draw(Graphics g)
    {
        double t = Now();
        g.ScaleTransform(scale, scale);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        g.InterpolationMode = InterpolationMode.HighQualityBicubic;
        g.Clear(Paper);
        using (var b = new SolidBrush(Panel)) g.FillRectangle(b, 0, 0, 360, H);
        DrawVase(g, t);
        DrawSide(g, t);
    }

    // ----- the vase: a twisted hexagon, printed one layer at a time, then turning -----

    static double Radius(double z) { return 0.58 + 0.20 * Math.Sin(Math.PI * (z * 0.95 + 0.12)) - 0.10 * z; }

    void DrawVase(Graphics g, double t)
    {
        float cx = 180, baseY = 352, r0 = 112, height = 236;
        double printed = Math.Min(1.0, t / PrintSeconds);              // share of layers laid down
        double spin = t <= PrintSeconds ? 0 : (t - PrintSeconds) * (stage == Stage.Installing ? 0.9 : 0.35);
        double yaw = 0.35 + spin;
        float tilt = 0.30f;                                            // how far we look down on it

        Func<double, double, PointF> project = (ang, z) =>
        {
            double r = Radius(z) * r0, a = ang + yaw;
            double x = r * Math.Cos(a), d = r * Math.Sin(a);
            return new PointF(cx + (float)x, baseY - (float)(z * height) + (float)(d * tilt));
        };
        Func<double, double, double> depth = (ang, z) => Math.Sin(ang + yaw);   // +1 nearest to us

        // build plate
        using (var plate = new SolidBrush(Color.FromArgb(222, 215, 200)))
            g.FillEllipse(plate, cx - 150, baseY - 150 * tilt, 300, 300 * tilt);
        using (var pen = new Pen(Color.FromArgb(60, Ink), 1f))
            g.DrawEllipse(pen, cx - 150, baseY - 150 * tilt, 300, 300 * tilt);

        double twist = 1.25;                                           // radians over the height
        int done = (int)Math.Floor(printed * Layers);
        double partial = printed * Layers - done;
        const int Sides = 6, Steps = 6 * 8;

        // corner edges, once there is a body to show
        double edges = Smooth(0.5, 1.0, printed);
        if (edges > 0)
        {
            for (int k = 0; k < Sides; k++)
            {
                double a0 = k * Math.PI * 2 / Sides;
                for (int i = 0; i < done; i++)
                {
                    double z1 = i / (double)Layers, z2 = (i + 1) / (double)Layers;
                    if (i + 1 > done) break;
                    double a1 = a0 + z1 * twist, a2 = a0 + z2 * twist;
                    double dd = depth(a1, z1);
                    int alpha = (int)(edges * (dd > 0 ? 200 : 40));
                    using (var pen = new Pen(Color.FromArgb(alpha, Ink), dd > 0 ? 1.4f : 1f))
                        g.DrawLine(pen, project(a1, z1), project(a2, z2));
                }
            }
        }

        // the layers: back halves faint, front halves dark; the newest layers in the signal colour
        for (int i = 0; i <= Math.Min(done, Layers - 1); i++)
        {
            double z = i / (double)Layers;
            double shareOfRing = i < done ? 1.0 : partial;
            if (shareOfRing <= 0) continue;
            int steps = (int)Math.Ceiling(Steps * shareOfRing);
            double fresh = printed < 1 ? Math.Max(0, 1 - (done - i) / 6.0) : 0;
            PointF prev = PointF.Empty;
            for (int s = 0; s <= steps; s++)
            {
                double u = Math.Min(s / (double)Steps, shareOfRing);
                // walk the hexagon outline: straight sides between corners
                double side = u * Sides;
                int k = (int)Math.Floor(side) % Sides;
                double f = side - Math.Floor(side);
                double a0 = k * Math.PI * 2 / Sides + z * twist, a1 = (k + 1) * Math.PI * 2 / Sides + z * twist;
                PointF p0 = project(a0, z), p1 = project(a1, z);
                var p = new PointF(p0.X + (p1.X - p0.X) * (float)f, p0.Y + (p1.Y - p0.Y) * (float)f);
                if (s > 0)
                {
                    double dd = depth(a0 + (a1 - a0) * f, z);
                    int alpha = dd > 0 ? (i % 4 == 0 ? 190 : 120) : 26;
                    Color c = Blend(Color.FromArgb(alpha, Ink), Color.FromArgb(Math.Max(alpha, 150), Signal), fresh);
                    using (var pen = new Pen(c, dd > 0 ? 1.1f : 0.9f)) g.DrawLine(pen, prev, p);
                }
                prev = p;
            }
            // the hot end, laying the line: heater block, nozzle, and the bead it leaves
            if (i == done && printed < 1)
            {
                using (var b = new SolidBrush(Ink))
                {
                    g.FillRectangle(b, prev.X - 2, prev.Y - 52, 4, 16);
                    g.FillRectangle(b, prev.X - 11, prev.Y - 36, 22, 13);
                    g.FillPolygon(b, new[] {
                        new PointF(prev.X - 6, prev.Y - 23), new PointF(prev.X + 6, prev.Y - 23),
                        new PointF(prev.X + 1.5f, prev.Y - 4), new PointF(prev.X - 1.5f, prev.Y - 4) });
                }
                using (var b = new SolidBrush(Signal)) g.FillEllipse(b, prev.X - 3, prev.Y - 3, 6, 6);
            }
        }

        // caption under the plate
        using (var f = new Font("Segoe UI", 10f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(InkSoft))
        {
            string cap = printed < 1 ? "layer " + Math.Min(Layers, done + 1) + " of " + Layers : "drag to rotate · scroll to zoom";
            var fmt = new StringFormat { Alignment = StringAlignment.Center };
            g.DrawString(cap.ToUpperInvariant(), f, b, new RectangleF(0, 412, 360, 16), fmt);
        }
    }

    static Color Blend(Color a, Color b, double k)
    {
        k = Math.Max(0, Math.Min(1, k));
        return Color.FromArgb((int)(a.A + (b.A - a.A) * k), (int)(a.R + (b.R - a.R) * k),
                              (int)(a.G + (b.G - a.G) * k), (int)(a.B + (b.B - a.B) * k));
    }

    static double Smooth(double a, double b, double x)
    {
        double t = Math.Max(0, Math.Min(1, (x - a) / (b - a)));
        return t * t * (3 - 2 * t);
    }

    // ----- the right-hand side: name, choices, button -----

    void DrawSide(Graphics g, double t)
    {
        // close
        if (stage != Stage.Installing)
        {
            bool hot = CloseBox.Contains(mouse);
            using (var pen = new Pen(hot ? Ink : InkSoft, 1.6f))
            {
                float x = CloseBox.X + 8, y = CloseBox.Y + 8, s = 10;
                g.DrawLine(pen, x, y, x + s, y + s);
                g.DrawLine(pen, x + s, y, x, y + s);
            }
        }

        g.DrawImage(icon, 392, 44, 46, 46);
        using (var f = new Font("Segoe UI Semibold", 27f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(Ink)) g.DrawString("Model Preview", f, b, 448, 40);
        using (var f = new Font("Segoe UI", 12f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(InkSoft)) g.DrawString("version " + Program.Version() + "  ·  free and open source", f, b, 451, 74);

        using (var f = new Font("Segoe UI", 14f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(Ink))
            g.DrawString("3D previews you can turn, and thumbnails, for STL, 3MF, STEP, IGES, GLB, FBX, OBJ and PLY files in File Explorer.",
                         f, b, new RectangleF(392, 112, 336, 60));

        if (stage == Stage.Done)
        {
            using (var f = new Font("Segoe UI Semibold", 16f, GraphicsUnit.Pixel))
            using (var b = new SolidBrush(Ink)) g.DrawString("Installed.", f, b, 392, 192);
            using (var f = new Font("Segoe UI", 13f, GraphicsUnit.Pixel))
            using (var b = new SolidBrush(Ink))
                g.DrawString("In File Explorer, press Alt+P to show the preview pane, then select a model. " +
                             "Drag to rotate, right-drag to pan, scroll to zoom.\n\n" +
                             "To open one in its own window: right-click it, Open with, Model Preview.",
                             f, b, new RectangleF(392, 218, 336, 110));
            Button(g, MainButton, "Open a model", true);
            Button(g, SecondButton, "Close", false);
        }
        else
        {
            bool locked = stage == Stage.Installing;
            Check(g, AssocRow, associate, locked, "Open these files with Model Preview",
                  "Double-click shows the model in its own window. Change it any time in Default apps.");
            Check(g, RefreshRow, refresh, locked, "Restart File Explorer when done",
                  "So models that already have thumbnails get new ones. Open folders close.");
            if (stage == Stage.Installing)
            {
                using (var f = new Font("Segoe UI Semibold", 15f, GraphicsUnit.Pixel))
                using (var b = new SolidBrush(Ink))
                    g.DrawString("Installing" + new string('.', (int)(t * 2) % 4), f, b, 392, 340);
                // a short bar running along the track
                using (var b = new SolidBrush(Color.FromArgb(40, Ink))) g.FillRectangle(b, 392, 372, 336, 3);
                double p = (t * 0.6) % 1.0;
                float x = 392 + (float)(p * 336 * 1.3) - 80;
                RectangleF bar = RectangleF.Intersect(new RectangleF(x, 372, 80, 3), new RectangleF(392, 372, 336, 3));
                using (var b = new SolidBrush(Signal)) g.FillRectangle(b, bar);
            }
            else
            {
                Button(g, MainButton, stage == Stage.Failed ? "Try again" : "Install", true);
                if (stage == Stage.Failed)
                    using (var f = new Font("Segoe UI", 12f, GraphicsUnit.Pixel))
                    using (var b = new SolidBrush(Error))
                        g.DrawString(failure, f, b, new RectangleF(392, 384, 336, 34));
            }
        }

        // credit
        using (var f = new Font("Segoe UI", 11f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(InkSoft))
        {
            var fmt = new StringFormat { Alignment = StringAlignment.Far };
            g.DrawString("MrSco's fork of Model Preview by Chainreactor", f, b, new RectangleF(392, 421, 336, 18), fmt);
        }
    }

    void Check(Graphics g, RectangleF row, bool on, bool locked, string title, string detail)
    {
        bool hot = !locked && row.Contains(mouse);
        var box = new RectangleF(row.X, row.Y + 2, 18, 18);
        using (var path = Rounded(box, 4))
        {
            if (on)
                using (var b = new SolidBrush(locked ? Color.FromArgb(140, Signal) : Signal)) g.FillPath(b, path);
            else
                using (var pen = new Pen(hot ? Ink : InkSoft, 1.4f)) g.DrawPath(pen, path);
        }
        if (on)
            using (var pen = new Pen(Paper, 2f) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round })
                g.DrawLines(pen, new[] { new PointF(box.X + 4.5f, box.Y + 9.5f), new PointF(box.X + 8f, box.Y + 13f), new PointF(box.X + 14f, box.Y + 5.5f) });
        using (var f = new Font("Segoe UI Semibold", 14f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(locked ? InkSoft : Ink)) g.DrawString(title, f, b, row.X + 28, row.Y);
        using (var f = new Font("Segoe UI", 12f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(InkSoft)) g.DrawString(detail, f, b, new RectangleF(row.X + 28, row.Y + 19, row.Width - 28, 34));
    }

    void Button(Graphics g, RectangleF r, string text, bool primary)
    {
        bool hot = r.Contains(mouse);
        using (var path = Rounded(r, 8))
        {
            if (primary)
                using (var b = new SolidBrush(hot ? Color.FromArgb(48, 48, 52) : Ink)) g.FillPath(b, path);
            else
                using (var pen = new Pen(hot ? Ink : InkSoft, 1.2f)) g.DrawPath(pen, path);
        }
        using (var f = new Font("Segoe UI Semibold", 15f, GraphicsUnit.Pixel))
        using (var b = new SolidBrush(primary ? Paper : Ink))
        {
            var fmt = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center };
            g.DrawString(text, f, b, r, fmt);
        }
    }

    static GraphicsPath Rounded(RectangleF r, float rad)
    {
        var p = new GraphicsPath();
        float d = rad * 2;
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
        p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
        p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure();
        return p;
    }
}
