print(2 in [1, 2, 3])
print(5 in [1, 2, 3])
print(5 not in [1, 2, 3])
print("b" in ["a", "b"])
print("ell" in "hello")
print("z" in "hello")
print("z" not in "hello")
d = {"k": 1, 3: "x"}
print("k" in d)
print(3 in d)
print("nope" in d)
print(1 in [])
for w in ["a", "q"]:
    if w in "abc":
        print(w, "found")
