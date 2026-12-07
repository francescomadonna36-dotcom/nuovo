HEXA STUDIOS - ROB RUN build 27148287 test update
================================================

Target Steam build: 27148287
GameAssembly.dll SHA-256:
13D7C840E774A0C5B614C9356EC2573DA315D83CBD60690EC57B2007696994D6

The installed GameAssembly.dll and global-metadata.dat were processed offline
with the source-built Unity 6 / metadata v39 Il2CppDumper fork from
https://github.com/vmpprotect/Il2CppDumper . No game process or driver was run
for this extraction.

An automated comparison found that all 135 managed field offsets in
robrun_offsets.h and robrun_sdk_offsets.h match the new dump. The PE signature
and three TypeInfo RVAs in rr_game.c were updated for the installed build.
The voice participant HideObjectEntityId is no longer a stored field. The
unverified +0x64 read was removed; voice-based hiding detection is disabled.
Two recoil/spread comments had an outdated namespace; their offsets are still
0x2A8 and 0x2B0 in the new dump.

Outfit Changer is restored. It swaps a local rendering lookup for outfits
already included in the game and does not change installed asset files.
The custom Skeleton model in Skin Changer remains unavailable: its old test
needed modified asset bundles, which the game integrity check rejected.
There is no code path in this build that installs those modified bundles.
The spoofer code was left unchanged.

The newer user-supplied game_sdk.h was added after the initial test archive.
All 15 TypeInfo RVAs in it match the local dump. Its code_registration and
metadata_registration RVAs were corrected to 0x690D540 and 0x78795E0 from
that dump. game_sdk.h is reference data and is not included by the executable;
this header update alone does not change runtime behavior.

Verification: build_port.bat completed; test_aim.bat passed; menu JavaScript
passed a syntax check; 68 outfit image resources were included. These offline
checks do not prove that ESP, aim or outfit switching works in a live server.
This is a test build, not a fully verified in-game release.
