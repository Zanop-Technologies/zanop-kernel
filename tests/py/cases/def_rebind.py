f = 1
def f():
    return "def"
print(f())
def f():
    return "second def"
print(f())
if len("ab") == 2:
    def g():
        return "yes"
else:
    def g():
        return "no"
print(g())
def outer():
    def g():
        return "inner"
    return g()
print(outer(), g())
