"""Inventory Pion host dispatches, intent emissions and references to their callers."""
from bisect import bisect_right
from collections import Counter, defaultdict
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
UI = HERE.parents[1] / "packages"
CHAR = r"'(?:\\.|[^'\\])*'"
TOKEN = re.compile(CHAR + r'|//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|[\w]+|::|=>|\S')
NAMED = re.compile(r'^(?:(?:pub|priv|extern|"C")\s+)*(?:fn|let|const)\s+([\w:]+)', re.M)
ARM = re.compile(r'^\s*(?:shell_ui::)?ShellIntent::(\w+)(?:\([^\n]*?\))?\s*=>', re.M)


def enclosing_calls(words):
    """Identify a callback's owning UI constructor, independently of source line numbers."""
    parents, pairs, stack = [], {}, []
    for i, word in enumerate(words):
        parents.append(stack[-1] if stack else None)
        if word in ("(", "{", "["):
            stack.append(i)
        elif word in (")", "}", "]"):
            if not stack or words[stack[-1]] != {")": "(", "}": "{", "]": "["}[word]:
                raise ValueError("Unbalanced Pion delimiters")
            pairs[stack.pop()] = i
    if stack:
        raise ValueError("Unbalanced Pion source")
    return parents, pairs


def guard(words, opening, lists):
    # Keep the predicate as part of the source identity: rebinding Alt+H to
    # Alt+J or changing a data-driven list invalidates the old exemption.
    for j in range(opening-1, max(-1, opening-110), -1):
        if words[j] in ("if", "for"):
            condition = words[j:opening]
            if words[j] == "for" and "in" in condition:
                source = condition[condition.index("in")+1:]
                if len(source) == 1 and source[0] in lists:
                    condition = condition + ["=", lists[source[0]]]
            return "".join(condition)
        if words[j] in ("{", "}", ";", "=>", "fn", "let", "return"):
            break
    return ""


def entry(words, parents, i, lists):
    ancestor, owner, guards = parents[i], "", []
    while ancestor is not None:
        if words[ancestor] == "{":
            predicate = guard(words, ancestor, lists)
            if predicate:
                guards.append(predicate)
        if not owner and words[ancestor] == "(" and ancestor and words[ancestor-1].isidentifier():
            name = words[ancestor-1]
            if name not in {"fn", "box", "each", "show", "Some", "By", "Is"}:
                label = next((s for s in words[ancestor+1:min(i, ancestor+22)] if s.startswith('"')), "")
                owner = name + ("/" + label if label else "")
        ancestor = parents[ancestor]
    constructor = owner.partition("/")[0]
    if "input" in constructor:
        gesture = "submit"
    elif "on_key" in constructor:
        gesture = "key"
    elif "drag" in constructor or "drop" in constructor:
        gesture = "drag"
    elif any(part in constructor for part in ("btn", "button", "press", "action", "primary", "secondary", "danger", "menu_item", "toggle")):
        gesture = "activate"
    else:
        gesture = "dispatch"
    return gesture + ":" + (owner or "body") + ("?" + "&".join(reversed(guards)) if guards else "")


def local_bindings(words, pairs):
    callbacks, intents = {}, {}
    for i in range(len(words)-5):
        if words[i] != "let" or words[i+2] != "=":
            continue
        if words[i+3:i+5] == ["fn", "("]:
            close = pairs[i+4]
            brace = next((j for j in range(close+1, min(close+20, len(words))) if words[j] == "{"), None)
            if brace is not None:
                callbacks[brace] = words[i+1]
        if words[i+3:i+5] == ["ShellIntent", "::"]:
            intents[i+1] = words[i+5]
    return callbacks, intents


def inventory(base=UI):
    refs, destinations, edges = defaultdict(list), defaultdict(set), defaultdict(set)
    records, counts = {}, Counter()
    roots = {"c_zan_bridge_invoke_json"}
    destinations["c_zan_bridge_invoke_json"].add("<bridge-forward>")
    def record(location, identity, direct, through):
        counts[identity] += 1
        key = f"{identity} #{counts[identity]}"
        records[key] = location, direct, through

    for path in sorted(base.rglob("*.pion")):
        if path.name.endswith(("_test.pion", "_bench.pion")):
            continue
        source = path.read_text(encoding="utf8")
        newlines = [m.start() for m in re.finditer("\n", source)]
        funcs = list(NAMED.finditer(source))
        declarations = [m.start() for m in funcs]
        arms = list(ARM.finditer(source))
        arm_offsets = [m.start() for m in arms]
        tokens = [m for m in TOKEN.finditer(source) if not m[0].startswith(("//", "/*"))]
        words = [m[0] for m in tokens]
        parents, pairs = enclosing_calls(words)
        callbacks, aliases = local_bindings(words, pairs)
        filename = path.relative_to(base).as_posix()
        local_symbols, intent_aliases = {}, {}
        list_definitions = defaultdict(dict)
        for start, end in pairs.items():
            if words[start] != "[" or start < 3 or words[start-1] != "=":
                continue
            declaration = start-2
            while declaration > 0 and words[declaration] not in {"let", "{", "}", ";", "="}:
                declaration -= 1
            if words[declaration] == "let":
                defining = bisect_right(declarations, tokens[declaration].start())-1
                if defining >= 0:
                    list_definitions[funcs[defining][1]][words[declaration+1]] = "".join(words[start:end+1])
        for brace, local in callbacks.items():
            owner = funcs[bisect_right(declarations, tokens[brace].start())-1][1]
            local_symbols[owner, local] = f"{filename}:{owner}:{local}"
        for index, variant in aliases.items():
            owner = funcs[bisect_right(declarations, tokens[index].start())-1][1]
            intent_aliases[owner, words[index]] = variant
        for i, word in enumerate(words):
            static_choice = (word == "(" and i+4 < len(words) and words[i+1].startswith('"')
                             and words[i+2] == "," and words[i+3].startswith('"') and words[i+4] == ",")
            if not word.isidentifier() and not static_choice:
                continue
            offset = tokens[i].start()
            n = bisect_right(declarations, offset)-1
            if n < 0 or offset < funcs[n].end():
                continue
            owner = funcs[n][1]
            name = owner.split("::")[-1]
            lists = list_definitions[owner]
            line = bisect_right(newlines, offset) + 1
            location = f"{filename}:{line}"
            if static_choice:
                if owner == "ov_build_static_actions":
                    choice = words[i+1:pairs[i]]
                    record(location, f"{filename} {owner} activate:command/{choice[2]} " + "".join(choice),
                           set(), {"command:" + choice[0]})
                continue
            a = bisect_right(arm_offsets, offset)-1
            arm = ("intent:" + arms[a][1] if a >= 0 and arm_offsets[a] >= declarations[n]
                   and name in {"handle_sidebar_intent", "build_ntp_view"} else None)
            enclosing = parents[i]
            while enclosing is not None and enclosing not in callbacks:
                enclosing = parents[enclosing]
            scope = local_symbols[owner, callbacks[enclosing]] if enclosing is not None else name
            symbol = local_symbols.get((owner, word), word)
            if words[i-1] != "let":
                refs[symbol].append((filename, owner, location, words, parents, i, scope, lists))
                edges[scope].add(symbol)
            if name == "ov_execute_action_id":
                parent = parents[i]
                while parent is not None:
                    if words[parent] == "{" and words[parent-5:parent-1] == ["if", "action_id", "=", "="]:
                        arm = "command:" + words[parent-1]
                        break
                    parent = parents[parent]
            if arm:
                edges[arm].add(symbol)
            direct = word == "invoke" and words[i-1] == "."
            menu = word == "sidebar_menu_item" and words[i-1] != "fn"
            intent = words[i:i+2] == ["emit", "("] and words[i-1] != "fn"
            if not (direct or menu or intent):
                continue
            start = i + 1
            if direct and words[start] == ")":
                start += 1
            if words[start] != "(":
                raise ValueError(f"{location}: classify this host callback reference")
            args = words[start+1:pairs[start]]
            methods, through = set(), set()
            if direct:
                if not args or not args[0].startswith('"'):
                    raise ValueError(f"{location}: classify dynamic RPC")
                methods.add(args[0][1:-1])
                action = "".join(args)
            elif intent:
                through = {"intent:" + args[j+2] for j in range(len(args)-2) if args[j:j+2] == ["ShellIntent", "::"]}
                if not through and args and (owner, args[0]) in intent_aliases:
                    through.add("intent:" + intent_aliases[owner, args[0]])
                if not through:
                    raise ValueError(f"{location}: resolve the intent alias before classifying it")
                action = "emit(" + "".join(args) + ")"
            else:
                label = next(x for x in args if x.startswith('"'))
                j = next((j for j in range(len(args)-2) if args[j] in ("run", "open_overlay") and args[j+1] == "("), None)
                if j is None:
                    raise ValueError(f"{location}: classify new menu dispatcher")
                action = label + "/" + "".join(args[j:j+4])
                methods.add("executeCommand" if args[j] == "run" else "openCommandOverlay")
            for symbol in (scope, arm):
                if symbol:
                    destinations[symbol].update(methods)
                    edges[symbol].update(through)
            roots.add(scope)
            record(location, f"{filename} {owner} {entry(words, parents, i, lists)} {action}", methods, through)

    # Propagate possible methods through named helpers and intent dispatch arms.
    while True:
        changed = False
        for symbol, children in edges.items():
            old = len(destinations[symbol])
            for child in children:
                destinations[symbol].update(destinations[child])
            changed |= old != len(destinations[symbol])
        if not changed:
            break
    queue = sorted(roots)
    while queue:
        callee = queue.pop()
        for filename, owner, location, words, parents, i, caller, lists in refs[callee]:
            record(location, f"{filename} {owner} {entry(words, parents, i, lists)} via:{callee}", set(), {callee})
            if caller not in roots:
                roots.add(caller)
                queue.append(caller)
    if not records:
        raise ValueError("No host call sites discovered")
    return {key: (location, ",".join(sorted(methods.union(*(destinations[v] for v in through)))) or "-")
            for key, (location, methods, through) in records.items()}


if __name__ == "__main__":
    for site, (location, methods) in sorted(inventory().items()):
        print(f"{location}\t{site}\t{methods}")
