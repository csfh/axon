use axum::{routing::get, Json, Router};
use serde::Serialize;

#[derive(Serialize)]
struct Message {
    hello: &'static str,
}

#[tokio::main]
async fn main() {
    let port = std::env::args().nth(1).expect("a port");
    let app = Router::new().route("/hello", get(|| async { Json(Message { hello: "world" }) }));
    let listener = tokio::net::TcpListener::bind(format!("127.0.0.1:{port}"))
        .await
        .expect("cannot listen");
    axum::serve(listener, app).await.expect("cannot serve");
}
