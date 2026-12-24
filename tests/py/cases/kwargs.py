def f(a, b=2, c=3):
    return [a, b, c]
print(f(1, c=9))
print(f(b=5, a=4))
print(f(c=1, b=2, a=3))
print(f(1, 2, c=7))
print(f(a=1))
g = lambda x, y=10: x - y
print(g(y=1, x=5))
print("a", "b", sep="-")
print("a", "b", "c", sep="")
print("x", end="")
print("y", end="!\n")
print(1, 2, sep=", ", end=";\n")
print("none", sep=None, end=None)
