import sys
print(len(sys.argv))
print(sys.argv[0] == "tests/py/cases/sys_argv.py")
print(sys.argv[1], sys.argv[2])
for a in sys.argv:
    print(len(a) > 0)
sys.argv.append("c")
print(len(sys.argv))
from sys import argv
print(argv[3])
for i in range(200):
    x = sys.argv
print([1, 2], "lists still available")
