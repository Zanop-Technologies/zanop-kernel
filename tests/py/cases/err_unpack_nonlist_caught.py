def f(*args):
    return args

for bad in [5, "ab", None, {"a": 1}]:
    try:
        f(*bad)
    except TypeError:
        print("TypeError")
