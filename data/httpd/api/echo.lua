local request = sys.call("http.request")
sys.call("http.response", {
  status = 200,
  headers = {["Content-Type"] = "text/plain"},
  body = request.body,
})
