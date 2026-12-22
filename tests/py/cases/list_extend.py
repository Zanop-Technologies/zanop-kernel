a = [1]
a.extend([2, 3])
print(a)
a.extend([])
print(a)
a.extend(a)
print(a)
b = []
b.extend("hi")
print(b)
print(a.extend([9]))
