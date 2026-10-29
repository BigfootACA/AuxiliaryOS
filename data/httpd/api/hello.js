const request = sys.call("http.request");
sys.call("http.response", {
  status: 200,
  headers: {"Content-Type": "application/json"},
  body: JSON.stringify({engine: "js", method: request.method, path: request.path}),
});
