d = {"a": 1, "b": 2, "c": 3, "d": 4}
del d["b"]
print(d)
print(d.pop("c"))
print(d)
print(d.pop("zz", -1))
print(d.pop("zz", None))
d["b"] = 99
print(d)
del d["a"]
print(len(d))
print(d.keys())
