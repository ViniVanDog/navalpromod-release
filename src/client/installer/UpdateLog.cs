using System;
using System.IO;
using System.Text;

namespace Promod.Installer;

// promod-install --update: a copy of the console in
// <copy>/NAPromod/update/install.log (appended, one block per run), and any
// crash written there before the process ends. The game starts the update
// and closes, so this file is the only record of what happened.
internal static class UpdateLog
{
    public static void Start(string target, string[] args)
    {
        try
        {
            string folder = Path.Combine(target, "NAPromod", "update");
            Directory.CreateDirectory(folder);
            var file = new StreamWriter(Path.Combine(folder, "install.log"), true, new UTF8Encoding(false)) { AutoFlush = true };
            file.WriteLine();
            file.WriteLine("== " + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + "  promod-install " + string.Join(" ", args));
            Console.SetOut(new Tee(Console.Out, file));
            Console.SetError(new Tee(Console.Error, file));
            AppDomain.CurrentDomain.UnhandledException += (_, e) =>
            {
                try { file.WriteLine("Crashed: " + e.ExceptionObject); }
                catch (Exception) { }
            };
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            Console.Error.WriteLine("No update log (" + error.Message + ").");
        }
    }

    private sealed class Tee : TextWriter
    {
        private readonly TextWriter screen, file;
        public Tee(TextWriter screen, TextWriter file) { this.screen = screen; this.file = file; }
        public override Encoding Encoding => screen.Encoding;
        public override void Write(char value) { Both(w => w.Write(value)); }
        public override void Write(string? value) { Both(w => w.Write(value)); }
        public override void WriteLine(string? value) { Both(w => w.WriteLine(value)); }
        public override void Flush() { Both(w => w.Flush()); }

        // The screen may be gone (no console): the file still gets it.
        private void Both(Action<TextWriter> write)
        {
            try { write(screen); } catch (Exception) { }
            try { write(file); } catch (Exception) { }
        }
    }
}
