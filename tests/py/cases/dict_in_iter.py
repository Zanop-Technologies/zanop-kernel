d = {"first": 1, "second": 2, "third": 3}
print("second" in d)
print("nope" in d)
print("nope" not in d)
print(2 in {1: "a", 2: "b"})
for k in d:
    print(k, d[k])
d["zero"] = 0
del d["first"]
d["first"] = 1
for k in d:
    print(k)
total = 0
for k in d:
    total = total + d[k]
print(total)
if d:
    print("non-empty")
print(3 in [1, 2, 3], "ell" in "hello", "z" in "hello")
