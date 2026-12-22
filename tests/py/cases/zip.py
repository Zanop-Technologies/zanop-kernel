for a, b in zip([1, 2, 3], ["x", "y", "z"]):
    print(a, b)
print(zip([1, 2, 3], [4, 5]))
print(zip([1], [2], [3]))
print(zip([], [1]))
print(zip("ab", [1, 2]))
names = ["a", "b"]
vals = [10, 20]
for n, v in zip(names, vals):
    print(n, v)
