def outer():
    y = 5
    f = lambda x: x + y
    return f(1)
try:
    outer()
except NameError:
    print("NameError")
outer()
