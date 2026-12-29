package main

import (
	"encoding/json"
	"net/http"
	"os"
)

type message struct {
	Hello string `json:"hello"`
}

func main() {
	http.HandleFunc("/hello", func(w http.ResponseWriter, _ *http.Request) {
		body, err := json.Marshal(message{Hello: "world"})
		if err != nil {
			http.Error(w, err.Error(), http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		_, _ = w.Write(body)
	})
	panic(http.ListenAndServe("127.0.0.1:"+os.Args[1], nil))
}
