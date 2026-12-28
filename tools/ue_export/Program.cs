// Exports FINAL FANTASY VII REBIRTH packages' objects, with every property, as JSON (CUE4Parse; the game's properties
// are unversioned, so it needs the property map UE4SS dumped: gamedata/usmap). Game-wide investigation tool
// (the ray tracing's lights: RayTracing/docs/plan.md, "The bake's light").
// Usage: ue_export <Paks dir> <usmap> <oo2core_9_win64.dll> <out dir> <package path> [<package path> ...]
//        ue_export <Paks dir> <usmap> <oo2core_9_win64.dll> --list <regular expression>   (the packages' paths)
//        ue_export --games   (CUE4Parse's game versions that name Final Fantasy)
// A package path as the game names it, e.g. End/Content/Level/Game/Field/1360-FERRY/Layout/1360-FERRY_Light.umap.
using CUE4Parse.Compression;
using CUE4Parse.Encryption.Aes;
using CUE4Parse.FileProvider;
using CUE4Parse.MappingsProvider;
using CUE4Parse.MappingsProvider.Usmap;
using CUE4Parse.UE4.Objects.Core.Misc;
using CUE4Parse.UE4.Versions;
using Newtonsoft.Json;

if (args.Length >= 1 && args[0] == "--games") {
  foreach (var name in Enum.GetNames(typeof(EGame)))
    if (name.Contains("Final", StringComparison.OrdinalIgnoreCase) || name.Contains("FF7", StringComparison.OrdinalIgnoreCase))
      Console.WriteLine(name);
  return 0;
}
if (args.Length < 5) {
  Console.Error.WriteLine("usage: ue_export <Paks dir> <usmap> <oodle dll> <out dir> <package path> [...]");
  return 2;
}
OodleHelper.Initialize(args[2]);
var game = Enum.GetNames(typeof(EGame)).FirstOrDefault(n => n.Contains("FF7Rebirth") || n.Contains("FinalFantasy7Rebirth"));
var version = new VersionContainer(game != null ? Enum.Parse<EGame>(game) : EGame.GAME_UE4_26);
Console.WriteLine($"game version {version.Game}");
var provider = new DefaultFileProvider(args[0], SearchOption.TopDirectoryOnly, version);
provider.MappingsContainer = new FileUsmapTypeMappingsProvider(args[1]);
provider.Initialize();
provider.SubmitKey(new FGuid(), new FAesKey("0x0000000000000000000000000000000000000000000000000000000000000000"));
provider.PostMount();
Console.WriteLine($"{provider.Files.Count} files");
if (args[3] == "--list") {
  var wanted = new System.Text.RegularExpressions.Regex(args[4], System.Text.RegularExpressions.RegexOptions.IgnoreCase);
  foreach (var name in provider.Files.Keys.Where(k => wanted.IsMatch(k)).Order()) Console.WriteLine(name);
  return 0;
}
Directory.CreateDirectory(args[3]);
for (var i = 4; i < args.Length; ++i) {
  var path = args[i];
  try {
    var exports = provider.LoadPackage(path).GetExports().ToList();
    var outPath = Path.Combine(args[3], Path.GetFileNameWithoutExtension(path) + ".json");
    File.WriteAllText(outPath, JsonConvert.SerializeObject(exports, Formatting.Indented));
    Console.WriteLine($"{path}: {exports.Count} exports -> {outPath}");
  } catch (Exception e) {
    Console.Error.WriteLine($"{path}: {e.GetType().Name}: {e.Message}");
  }
}
return 0;
