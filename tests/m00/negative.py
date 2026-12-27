"""M00-A/C：在当前构建目录的临时子目录内验证具体失败原因。"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def run(*command, failure=None):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, env={**os.environ, "LC_ALL": "C"})
    print(*command, "exit=", result.returncode, flush=True)
    if failure is None:
        if result.returncode != 0:
            raise RuntimeError(result.stdout)
    else:
        match = re.search(failure, result.stdout)
        if result.returncode <= 0 or not match:
            raise RuntimeError(f"未观察到预期失败 {failure}\n{result.stdout}")
        print(match.group())


def check(case, cmake, work):
    def configure(source, name, *options, failure=None):
        target = work / name
        run(cmake, "-S", source, "-B", target, "-G", "Ninja",
            "-DCMAKE_CXX_COMPILER=/usr/bin/g++",
            "-DCMAKE_MAKE_PROGRAM=/usr/local/bin/ninja",
            *options, failure=failure)
        return target

    if case == "old_boost":
        configure(ROOT, "old", "-DRELAYIM_BOOST_PREFIX=/usr",
                  failure=r'(?s)requested version "1\.92\.0".*?/usr/[^\s]*BoostConfig\.cmake, version: 1\.83\.0')
        return

    broken = configure(HERE / "link", "broken", "-DLINK_JSON=OFF")
    run(cmake, "--build", broken, "--parallel", "1",
        failure=r"undefined reference to [^\n]*boost::json::parse\(")
    restored = configure(HERE / "link", "restored", "-DLINK_JSON=ON")
    run(cmake, "--build", restored, "--parallel", "1")
    run(restored / "json_link")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("case", choices=["old_boost", "missing_link"])
    parser.add_argument("cmake", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=Path.cwd(), prefix="m00-") as tmp:
        check(args.case, args.cmake, Path(tmp))
