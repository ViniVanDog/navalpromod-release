using Promod.UiExport;

// promod-uiexport --game "<Naval Action folder>" [--out <folder>]
// Writes Promod.PortEquipment.zip, Promod.PortPerks.zip and Promod.ItemIcons.zip into <folder>
// (default: <game>/NAPromod/ui), which the Promod lobby reads.
string game = null, output = null;
for (int i = 0; i < args.Length; i++)
{
    if (args[i] == "--game" && i + 1 < args.Length) game = args[++i];
    else if (args[i] == "--out" && i + 1 < args.Length) output = args[++i];
    else { Console.Error.WriteLine("usage: promod-uiexport --game <Naval Action folder> [--out <folder>]"); return 2; }
}
if (game == null) { Console.Error.WriteLine("usage: promod-uiexport --game <Naval Action folder> [--out <folder>]"); return 2; }
output ??= Path.Combine(game, "NAPromod", "ui");
try
{
    foreach (string line in Exporter.ExportAll(game, output)) Console.WriteLine(line);
    Console.WriteLine("written to " + Path.GetFullPath(output));
    return 0;
}
catch (Exception error)
{
    Console.Error.WriteLine("export failed: " + error.Message);
    return 1;
}
