import sys
sys.call("http.response", {
  "status": 200,
  "headers": {"Content-Type": "application/json"},
  "body": '{"engine":"py","ready":true}',
})
