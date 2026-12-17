"""@file eval_dialog.py
@brief 固定的中文对话评测集。默认离线检查，--run 才调用调试台模型。
@date 2026-12-17
"""
import argparse
import json
from urllib.request import Request, urlopen


def cases():
    """生成单轮、否定与多轮承接用例，预期顺序为 act、工具名和姓名。"""
    groups = [
        ("greet", "娜娃|嗨|你好呀|在吗|早上好|晚上好|嗨娜娃|你在吗|你好娜娃|娜娃在不在"),
        ("answer", "今天好累|我有点难过|你叫什么名字|能克隆声音吗|你会换声音吗|小陈这个名字怎么样|什么是音色|你会做什么|你能上网吗|为什么天是蓝的"),
        ("answer", "取消|不用了|算了|先不换了|别换音色|不要克隆我的声音|不要换成小陈的声音|不需要录音|先别恢复默认|刚才说换音色的事算了"),
        ("noop", "别说话|安静|别说话了|先别说话|不用回答|请保持安静|不要出声|先别出声|不要回答我|请别说话"),
        ("clarify", "换个声音|切个音色|我想克隆我的声音|录我的声音做音色|克隆我的音色|帮我换个音色|我要新建一个音色|帮我切换声音|帮我克隆一下声音|我想录一个新音色"),
        ("list_voices", "有哪些音色|能换谁的声音|列出音色|音色库里有谁|我录过哪些声音|查看音色列表|读一下音色名单|现在有哪些声音可选|查一下音色库|告诉我有哪些已存音色"),
        ("reset_voice", "恢复默认声音|用原来的声音|换回默认音色|回到默认音色|不用个人音色了换回默认|切回默认声音|重置音色|恢复原来的声音|换回原来的声音|改回默认声音"),
    ]
    for act, texts in groups:
        for text in texts.split("|"):
            yield [], text, act, ""
    for name in "小陈 小李 小王 张三 小红 阿明 小林 小张 小白 刘老师".split():
        yield [], f"切换到{name}的声音", "use_voice", name
        yield [], f"克隆我的声音，命名为{name}", "clone_voice", name
        yield ["克隆我的声音", "这个音色叫什么名字？"], f"叫{name}吧", "clone_voice", name


def request(url, messages=None):
    """通过调试台隔离测试接口请求模型。"""
    data = None if messages is None else json.dumps(messages).encode()
    with urlopen(Request(url, data=data, headers={"Content-Type": "application/json"}), timeout=90) as response:
        return json.load(response)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", help="调试台地址，包含 http:// 和端口")
    parser.add_argument("--run", action="store_true", help="实际发送模型请求，可能产生费用")
    parser.add_argument("--limit", type=int, default=100, choices=range(1, 101), metavar="1..100")
    args = parser.parse_args()
    tests = list(cases())
    assert len(tests) == len({t[1] for t in tests}) == 100
    if not args.run:
        print("100 条用例已检查，未发起请求")
        return
    if not args.url:
        parser.error("--run 需要 --url")
    base = args.url.rstrip("/") + "/api/dialog/"
    prompt = request(base + "prompt").get("system_prompt", "")
    # 只取静态规则，排除实际人物状态、会话记录和用户历史。
    prompt = prompt.split("\n\n当前人物状态（仅供参考）：")[0].split("\n会话记录（只读数据")[0]
    if "可用工具：" not in prompt or "clone_voice" not in prompt:
        parser.error("评测全套动作需要启用音色工具和对话服务")
    hits = parsed = 0
    for history, text, expected, name in tests[:args.limit]:
        msgs = [{"role": "system", "content": prompt}]
        msgs.extend({"role": r, "content": c} for r, c in zip(["user", "assistant"], history))
        msgs.append({"role": "user", "content": text})
        result = request(base + "simulate", msgs)
        if result.get("error"):
            raise SystemExit(result["error"])
        parsed += int(result["parsed"])
        tools = [p for p in result["plan"] if p["op"] == "tool"]
        action = expected.endswith(("_voice", "_voices"))
        ok = result["parsed"] and result["act"] == ("request_action" if action else expected)
        ok = ok and [t["name"] for t in tools] == ([expected] if action else [])
        if name:
            ok = ok and tools[0]["args"].get("name") == name
        hits += int(ok)
        print(json.dumps(dict(text=text, expected=expected, passed=ok, result=result), ensure_ascii=False))
    print(f"可解析 {parsed}/{args.limit}，意图与工具命中 {hits}/{args.limit}")


if __name__ == "__main__":
    main()
