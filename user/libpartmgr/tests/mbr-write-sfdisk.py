import json
import os
import subprocess
import sys
import tempfile


def main():
    binary, build_directory = sys.argv[1:]
    with tempfile.TemporaryDirectory(dir=build_directory) as directory:
        image = os.path.join(directory, "disk.img")
        subprocess.run([binary, image], check=True)
        dump = subprocess.check_output(["sfdisk", "--dump", image], text=True)
        result = json.loads(subprocess.check_output(["sfdisk", "--json", image], text=True))
        partitions = result["partitiontable"]["partitions"]
        actual = [(int(partition["node"][len(image):]), partition["start"],
                   partition["size"], partition["type"])
                  for partition in partitions]
        expected = [(1, 2048, 4096, "83"), (2, 8192, 45056, "f"),
                    (5, 10240, 2048, "83"), (6, 14336, 2048, "7"),
                    (7, 18432, 2048, "82")]
        if actual != expected:
            raise AssertionError(f"MBR serialization: {actual}; expected {expected}")
        print(dump)


if __name__ == "__main__":
    main()
