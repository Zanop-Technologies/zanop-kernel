d = {"x": 1, "y": 2, "z": 3}
print(d.keys())
print(d.values())
print(d.items())
print(d.get("y"))
print(d.get("q"))
print(d.get("q", 0))
print(sum(d.values()))
for p in d.items():
    print(p[0], p[1])
