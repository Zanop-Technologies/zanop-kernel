# try/except with each builtin exception type, raised by the interpreter itself
try:
    x = 1 // 0
except ZeroDivisionError:
    print("zero")

try:
    y = [1, 2][5]
except IndexError as e:
    print("index:", e)

try:
    d = {"a": 1}
    z = d["b"]
except KeyError as e:
    print("key:", e)

try:
    n = int("abc")
except ValueError:
    print("value")

try:
    t = 1 + "a"
except TypeError:
    print("type")

try:
    print(nope)
except NameError as e:
    print(e)

# no exception: the handler is skipped
try:
    print("fine")
except ValueError:
    print("unreachable")
print("done")
