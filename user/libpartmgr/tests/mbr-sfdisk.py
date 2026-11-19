import json
import os
import subprocess
import sys
import tempfile


def main():
    binary, build_directory = sys.argv[1:]
    with tempfile.TemporaryDirectory(dir=build_directory) as directory:
        image = os.path.join(directory, "disk.img")
        with open(image, "wb") as disk:
            disk.truncate(64 * 1024 * 1024)
        layout = """label: dos
unit: sectors

start=2048, size=4096, type=83
start=8192, size=90000, type=f
,
,
start=10240, size=8192, type=83
start=22528, size=8192, type=82
"""
        subprocess.run(["sfdisk", image], input=layout, text=True,
                       check=True, stdout=subprocess.DEVNULL)
        dump = subprocess.check_output(["sfdisk", "--json", image], text=True)
        actual = subprocess.check_output([binary, image], text=True).splitlines()
        expected = []
        for partition in json.loads(dump)["partitiontable"]["partitions"]:
            partition_type = int(partition["type"], 16)
            if partition_type in (0x05, 0x0f, 0x85):
                continue
            number = int(partition["node"][len(image):])
            expected.append(f"{number} {partition['start']} {partition['size']} "
                            f"{partition_type:02x}")
        if actual != expected:
            raise AssertionError(f"reader: {actual}; sfdisk: {expected}")
        print(f"sfdisk agreement: {len(actual)} partitions")


if __name__ == "__main__":
    main()
