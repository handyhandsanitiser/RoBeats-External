# RoBeats External

An updated, undetected fork of [Vi4er's RoBeats External Autoplayer](https://github.com/Vi4er/RoBeats-External-Autoplayer).

## Demo

https://github.com/user-attachments/assets/7345dfec-4548-4e1b-9937-7b99aa809d4d

Press play on the clip.

## Use

Grab the zip from [releases](https://github.com/handyhandsanitiser/RoBeats-External/releases), extract
it and run `RoBeats External.exe`. 

Keep `RoBeats.dll` in the same folder as the exe or it won't load.

## Building

```
msbuild RoBeats\RoBeats\RoBeats.vcxproj /p:Configuration=Release /p:Platform=x64
msbuild UI\ImGuiUI\ImGuiUI.vcxproj /p:Configuration=Release /p:Platform=x64
```

The exe ends up in `UI\ImGuiUI\bin\x64\Release\`. Dear ImGui is already in `UI\ImGuiUI\vendor`.

## Tests

```
msbuild UI\ImGuiUI\tests\config_test.vcxproj /p:Configuration=Release /p:Platform=x64
msbuild UI\ImGuiUI\tests\offsets_test.vcxproj /p:Configuration=Release /p:Platform=x64
UI\ImGuiUI\tests\bin\config_test.exe
UI\ImGuiUI\tests\bin\offsets_test.exe
```

Both print PASS and exit 0. offsets_test skips the network part unless you pass `--live`.
