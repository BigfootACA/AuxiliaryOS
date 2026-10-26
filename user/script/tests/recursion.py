import sys
def recurse():
    return recurse()
caught = False
try:
    recurse()
except RuntimeError:
    caught = True
assert caught
sys.call("print", "script recursion: caught")
