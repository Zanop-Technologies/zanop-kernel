def attempt():
    import broken
for i in range(20):
    try:
        attempt()
    except SyntaxError as e:
        last = e
print(last)
try:
    import badchar
except Exception as e:
    print(e)
import fine
print(fine.f())
def later():
    return "main still parses names"
print(later())
import registry
try:
    import flaky
except ValueError as e:
    print("ValueError:", e)
import flaky
print(flaky.get(), registry.tries)
first = registry.funcs[0]
print(first())
