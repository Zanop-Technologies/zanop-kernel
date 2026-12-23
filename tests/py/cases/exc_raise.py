# raise with a message, a bare class, an instance, and from inside a function
def check(n):
    if n < 0:
        raise ValueError("negative: " + str(n))
    return n * 2

try:
    print(check(3))
    print(check(-1))
    print("unreachable")
except ValueError as e:
    print("caught", e)
    print(str(e) + "!")
    print(f"{e!r}")

try:
    raise TypeError
except TypeError as e:
    print("bare class", len(str(e)))

err = KeyError("k")
try:
    raise err
except KeyError as e:
    print("instance", e)

try:
    raise IndexError("a") from err
except IndexError as e:
    print("from", e)

try:
    raise 42
except TypeError as e:
    print(e)
