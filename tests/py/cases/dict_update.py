d = {"a": 1}
d["b"] = 2
d["c"] = 3
print(d)
d["a"] = 10
print(d)
print(len(d))
d[5] = "five"
print(d[5])
n = d["a"]
d["a"] = n + 1
print(d["a"])
