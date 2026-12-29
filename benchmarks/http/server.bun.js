Bun.serve({
  hostname: "127.0.0.1",
  port: Number(process.argv[2]),
  fetch(req) {
    if (new URL(req.url).pathname === "/hello") {
      return Response.json({ hello: "world" });
    }
    return new Response("not found", { status: 404 });
  },
});
