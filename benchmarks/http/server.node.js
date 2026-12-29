const http = require("node:http");

http
  .createServer((req, res) => {
    if (req.url === "/hello") {
      res.setHeader("Content-Type", "application/json");
      res.end(JSON.stringify({ hello: "world" }));
    } else {
      res.statusCode = 404;
      res.end("not found");
    }
  })
  .listen(Number(process.argv[2]), "127.0.0.1");
