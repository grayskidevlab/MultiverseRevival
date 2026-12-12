"""Play a full LAN round on two hidden game instances. See docs/lan_coop.md."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]

# Both clients synchronize on the observed screens, never on one another's frame count.
host = """key F9
until LanMenu 300
press A
until LanPlay 900
"""
guest = """key F9
until LanRooms 900
press Down
shot listing
press A
until LanPlay 600
key F6
"""
winner = """hold Right 90
until LanFinish 360
shot finish
press A
until LanSpectate 120
shot watching
"""
runner = """until LanRunner 600
wait 45
hold Right 90
"""
vote = """until LanResults 1500
shot results
"""
first = """wait 60
press A
until LanVoted 180
shot vote
"""
second = """until LanVoted 600
wait 40
press A
"""
restart = """until LanPlay 600
wait 12
shot replay
"""
close = """wait 120
press Start
until LanPause 120
shot paused
press Right
press A
wait 100
"""
returned = """until LanMenu 600
shot returned
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Path to the compiled game executable")
    parser.add_argument("pack", type=Path, help="Path to MultiverseRevival.pak on the same disk")
    parser.add_argument("--host-first", action="store_true", help="Host finishes before guest")
    args = parser.parse_args()
    work = Path(tempfile.mkdtemp(prefix="lan-test-", dir=args.game.resolve().parent))
    print("Test files and screenshots in", work, flush=True)

    # Keep the test stage on the host only. Use a familiar flat section with a short run to the flag.
    level = json.loads((root / "data/ours/Tutorial/Tutorial.map").read_text(encoding="utf-8"))
    level.update(Title="LAN sprint", Time=90, Enemy=[],
                 EventObject=[dict(Type=6001, X=126, Y=208), dict(Type=6002, X=156, Y=208)],
                 Item=[dict(Index=12 * 128 + 6, Type=2037)])
    walks = {
        "host": host + (winner if args.host_first else runner) + vote + first + restart + close,
        "guest": guest + (runner if args.host_first else winner) + vote + second + restart + returned,
    }
    env = dict(os.environ, SDL_AUDIODRIVER="dummy", MVR_LAN_LOOPBACK_ONLY="1",
               MVR_ONLINE_SERVER="http://127.0.0.1:1")
    processes = {}
    for role, walk in walks.items():
        folder = work / role
        folder.mkdir()
        shutil.copy2(args.game, folder / args.game.name)
        os.link(args.pack.resolve(), folder / "MultiverseRevival.pak")
        (folder / "lan.walk").write_text(walk, encoding="ascii")
        if role == "host":
            (folder / "sprint.map").write_text(json.dumps(level), encoding="utf-8")

    try:
        for role in walks:
            folder = work / role
            mode = ["--play-level", "sprint.map"] if role == "host" else ["--levels", "2"]
            with (folder / "game.log").open("wb") as log:
                processes[role] = subprocess.Popen(
                    [str(folder / args.game.name), "--hidden", *mode, "--pad-script", "lan.walk"],
                    cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT)
        for process in processes.values():
            process.wait(timeout=100)
    finally:
        for process in processes.values():
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)

    for role, process in processes.items():
        folder = work / role
        log = (folder / "lan.walk.log").read_text(encoding="utf-8")
        if process.returncode or "0 failed" not in log or "FAIL" in log:
            raise SystemExit(f"{role} failed\n{log}")
        config = json.loads((folder / "config.json").read_text(encoding="utf-8"))
        expected = 10 if (role == "host") == args.host_first else 0
        actual = config.get("Stats", {}).get("Coins", 0)
        if actual != expected:
            raise SystemExit(f"{role} received {actual} Shop coins, expected {expected}")
        print(role, log.splitlines()[-1], actual, "Shop coins")
    if not (work / "guest/MyLevels/LAN sprint.sfmb_map").is_file():
        raise SystemExit("The guest's level copy is missing")


if __name__ == "__main__":
    main()
