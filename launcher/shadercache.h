// CoD2 Online launcher: mtld3d's shader cache lives on from one game to the next, Mac only (included by launcher.cpp after
// the start-up guard; single TU). docs\LAUNCHER.md "Shader cache on a Mac", docs\FIXES.md #51.
//
// mtld3d (Direct3D 9 on Metal) writes every shader and pipeline it built to mtld3d_shaders.bin next to the game's exe, and
// builds them all at the next start, before the first picture. Our game runs from the temporary loader folder, which is
// removed after every game, so that file never saw a second start. Between two games it is kept in
// Documents\My Games\CoD2-Online\cache\shaders\.
//
// It is moved, not copied, and it only goes back after a game that showed a picture. A start that crashes or hangs loses it,
// so a damaged file can never stop the game twice.
#pragma once

namespace shadercache {
static const wchar_t* const kFile = L"\\mtld3d_shaders.bin";
static ws KeptDir() { ws h = HomeDir(); return h.empty() ? h : h + L"\\cache\\shaders"; }

// Also from one disk to another. Nothing to move is normal: the first start, or a Direct3D without such a file.
static void Move(const ws& fromDir, const ws& toDir, const char* what) {
    uint64_t size = 0;
    if (fromDir.empty() || toDir.empty() || !FileSize(fromDir + kFile, size)) return;
    MkDirs(toDir);
    if (MoveFileExW((fromDir + kFile).c_str(), (toDir + kFile).c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_REPLACE_EXISTING))
        Log("shader cache: %llu KB %s", (unsigned long long)((size + 1023) / 1024), what);
    else
        Log("shader cache: could not be %s (error %lu)", what, GetLastError());
}
// Right before the game starts.
static void PutIn(const ws& loader) { Move(KeptDir(), loader, "put next to the game"); }
// After the game; `since` = the start of that game. Also at the start for a loader folder that a killed launcher left behind
// (since = 0: the log is then still the one of that game).
static void TakeOut(const ws& loader, uint64_t since) {
    if (ReadStartLog(since) == StartLog::Presented) Move(loader, KeptDir(), "kept for the next start");
}
// After a start that crashed or showed no picture, before the next try.
static void Drop(const ws& loader) {
    if (DeleteFileW((loader + kFile).c_str())) Log("shader cache: dropped, the start failed");
}
}
