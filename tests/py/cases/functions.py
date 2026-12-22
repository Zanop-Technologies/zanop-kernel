def add(a, b):
    return a + b
def fact(n):
    if n <= 1:
        return 1
    return n * fact(n - 1)
def nothing():
    pass
def early(n):
    for i in range(10):
        if i == n:
            return i * 100
    return -1
print(add(2, 3))
print(add("a", "b"))
print(fact(10))
print(nothing())
print(early(3))
print(early(50))
