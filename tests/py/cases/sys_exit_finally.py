import sys
def work():
    try:
        try:
            sys.exit(7)
        except Exception:
            print("not reached: SystemExit is not an Exception")
        finally:
            print("inner finally")
    finally:
        print("outer finally")
work()
print("after")
