import os
import shutil
import subprocess
import sys
import tempfile


def main():
    binary, build_directory = sys.argv[1:3]
    sgdisk = shutil.which("sgdisk")
    with tempfile.TemporaryDirectory(dir=build_directory) as directory:
        image = os.path.join(directory, "gpt.img")
        with open(image, "wb") as disk:
            disk.truncate(64 * 1024 * 1024)
        if len(sys.argv) < 4 or sys.argv[3] != "blank":
            if sgdisk:
                subprocess.run([sgdisk, "--new=1:2048:+2M", image], check=True,
                               stdout=subprocess.DEVNULL)
            else:
                subprocess.run(["sfdisk", image], input="label: gpt\n2048,4096\n",
                               text=True, check=True, stdout=subprocess.DEVNULL)
        subprocess.run([binary, image], check=True)
        subprocess.run([sgdisk, "-v", image] if sgdisk else
                       ["sfdisk", "--verify", image], check=True)


if __name__ == "__main__":
    main()
