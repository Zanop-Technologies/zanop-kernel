print("start")
try:
    raise ValueError("not handled here")
except KeyError:
    print("no")
finally:
    print("cleanup")
print("unreachable")
